/**
 ******************************************************************************
 * @file    bootloader.h
 * @brief   Bootloader — application validation and jump logic.
 *
 * Memory layout (STM32H7A3ZITXQ, 2 MB Flash, DUAL-BANK: 2 x 1MB, 8KB sectors):
 *
 *   0x08000000 +------------------+  Bank 1, sectors 0-15
 *              |   Bootloader     |  128 KB  (this project)
 *   0x08020000 +------------------+  Bank 1, sectors 16-127
 *              |   Application    |  896 KB
 *   0x08100000 +------------------+  Bank 2, sectors 0-126
 *              |   Application    |  1016 KB
 *   0x081FE000 +------------------+  Bank 2, sector 127 (last sector)
 *              |   BL metadata    |  8 KB    (magic/size/CRC32/signature)
 *   0x081FFFFF +------------------+
 *
 * Sector erase is bank-relative on this device, so anything spanning the
 * 0x08100000 boundary needs two HAL_FLASHEx_Erase() calls — see
 * BL_EraseApp() in bootloader.c. Getting this wrong (erasing only one bank)
 * silently leaves the other bank's sectors unerased; programming into
 * unerased Flash there produces an uncorrectable ECC error on readback.
 *
 * The bootloader:
 *   1. Blinks LED_GREEN rapidly while waiting (BL_TIMEOUT_MS).
 *   2. If the USER button is held, it stays in bootloader mode (LED_RED).
 *   3. Otherwise it validates the application and jumps to it.
 *   4. If no valid application is found, it blinks LED_RED indefinitely.
 ******************************************************************************
 */

#ifndef __BOOTLOADER_H
#define __BOOTLOADER_H

#ifdef __cplusplus
extern "C" {
#endif

#include "stm32h7xx_hal.h"
#include "stm32h7xx_nucleo.h"
#include "bl_crypto.h"
#include <stdint.h>
#include <string.h>

/* ---------------------------------------------------------------------------
 * Flash layout
 * ---------------------------------------------------------------------------*/

/** Start address of the application in Flash. Must match the Application
 *  project's linker script FLASH ORIGIN. */
#define APP_START_ADDRESS       0x08020000U
/** End of the usable Flash (2 MB device). */
#define FLASH_END_ADDRESS       0x081FFFFFU

/* ---------------------------------------------------------------------------
 * Bootloader behaviour
 * ---------------------------------------------------------------------------*/

/** How long (ms) the bootloader waits for a button press before jumping. */
#define BL_TIMEOUT_MS           3000U

/** LED blink period (ms) during the countdown. */
#define BL_BLINK_PERIOD_MS      200U

/* ---------------------------------------------------------------------------
 * Firmware update — password and flash layout
 * ---------------------------------------------------------------------------*/

/** Password required to enter firmware update mode.
 *  Change this before deploying. Protected inside bootloader Flash. */
#define BL_UPDATE_PASSWORD      "admin123"

/* ---------------------------------------------------------------------------
 * Flash geometry — STM32H7A3xxQ is DUAL-BANK: 2 banks x 1 MB, each bank
 * divided into 128 sectors of 8 KB (verified against this device's own CMSIS
 * header, Drivers/CMSIS/Device/ST/STM32H7xx/Include/stm32h7a3xxq.h:
 * FLASH_BANK_SIZE=1MB, FLASH_SECTOR_SIZE=0x2000, FLASH_SECTOR_TOTAL=128 — do
 * NOT trust generic STM32H7 documentation here, other H7 subfamilies (e.g.
 * H743/753) use a different geometry (128 KB sectors, 256-bit flash words).
 *
 *   Bank 1: 0x08000000-0x080FFFFF, sectors 0-127, 8 KB each
 *   Bank 2: 0x08100000-0x081FFFFF, sectors 0-127, 8 KB each
 *
 * The bootloader (128 KB) occupies Bank 1 sectors 0-15. The application
 * region (0x08020000-0x081FFFFF, 1920 KB) spans Bank 1 sectors 16-127 (896 KB)
 * PLUS the entirety of Bank 2 (1024 KB). Sector erase is bank-relative on this
 * part, so anything spanning both banks needs TWO HAL_FLASHEx_Erase() calls
 * — see BL_EraseApp(). Getting this wrong (e.g. erasing only Bank 1) silently
 * leaves Bank 2 unerased; programming into unerased Flash there produces an
 * uncorrectable ECC double-bit error on readback (a precise BusFault). ------*/
#define FLASH_SECTOR_BYTES       0x2000U   /* 8 KB, this device's real sector size */
#define FLASH_SECTORS_PER_BANK   128U

/** Bank 1 sector at which the application region begins (after the
 *  bootloader's 16 sectors = 128 KB). */
#define APP_BANK1_SECTOR_START   16U
/** Remaining Bank 1 sectors belonging to the application region. */
#define APP_BANK1_SECTOR_COUNT   (FLASH_SECTORS_PER_BANK - APP_BANK1_SECTOR_START)  /* 112 */
/** All of Bank 2 belongs to the application region. */
#define APP_BANK2_SECTOR_COUNT   FLASH_SECTORS_PER_BANK                              /* 128 */

/** The very last sector of the application region (Bank 2, sector 127) is
 *  reserved for firmware metadata (magic / size / CRC32 / signature) and is
 *  never part of the executable image. Keeping it as a dedicated,
 *  separately-erased sector means the metadata can be erased up front and
 *  (re)written only once the whole image has been received and verified —
 *  see BL_ReceiveAndFlash(). */
#define APP_METADATA_ADDRESS    (FLASH_END_ADDRESS + 1U - FLASH_SECTOR_BYTES)

/** Maximum firmware size the bootloader will accept over UART — the full
 *  1920 KB application region minus the reserved 8 KB metadata sector. */
#define APP_MAX_FW_SIZE         (APP_METADATA_ADDRESS - APP_START_ADDRESS)

/** Magic value identifying a valid metadata record. 'BLFD' in ASCII. */
#define BL_FW_METADATA_MAGIC    0x424C4644U

/** Metadata layout version. Bump if BL_FwMetadata_t changes so an old
 *  bootloader never misreads a newer record (or vice-versa). */
#define BL_FW_METADATA_VERSION  2U

/** UART receive chunk size — must be a multiple of 16 (flash word size). */
#define BL_CHUNK_SIZE           256U

/** Seconds the bootloader waits for the password before giving up. */
#define BL_AUTH_TIMEOUT_MS      30000U

/* ---------------------------------------------------------------------------
 * Valid RAM ranges for the application stack pointer sanity check
 * (covers DTCMRAM1, DTCMRAM2, and AXI SRAM on STM32H7A3)
 * ---------------------------------------------------------------------------*/
#define VALID_RAM_START         0x20000000U   /* start of DTCMRAM1 */
#define VALID_RAM_END           0x24100000U   /* end of AXI SRAM (1 MB) */

/* ---------------------------------------------------------------------------
 * Firmware metadata — written to APP_METADATA_ADDRESS only after a firmware
 * image has been fully received, CRC-checked AND signature-verified.
 *
 * Layout is exactly 96 bytes = 6 STM32H7 Flash words (16 bytes each), so it
 * can be programmed as whole words with no leftover. Do not reorder fields
 * without bumping BL_FW_METADATA_VERSION.
 * ---------------------------------------------------------------------------*/
typedef struct {
    uint32_t magic;        /**< Must equal BL_FW_METADATA_MAGIC. */
    uint32_t meta_version; /**< Layout version (BL_FW_METADATA_VERSION). */
    uint32_t fw_size;      /**< Size in bytes of the application image. */
    uint32_t fw_version;   /**< Monotonic application version (anti-rollback). */
    uint32_t crc32;        /**< CRC32 of the image — fast integrity pre-check. */
    uint32_t reserved0;    /**< Pad — must be 0xFFFFFFFF. */
    uint32_t reserved1;    /**< Pad — must be 0xFFFFFFFF. */
    uint32_t reserved2;    /**< Pad — must be 0xFFFFFFFF. */
    uint8_t  signature[BL_SIG_SIZE]; /**< ECDSA-P256 r||s over SHA256(ver||size||image). */
} BL_FwMetadata_t;

/* ---------------------------------------------------------------------------
 * Return codes
 * ---------------------------------------------------------------------------*/
typedef enum {
    BL_OK             = 0,  /**< Valid, CRC- and signature-verified application. */
    BL_NO_APP         = 1,  /**< No metadata record (erased/never flashed). */
    BL_BAD_SP         = 2,  /**< Stack pointer does not point inside valid RAM. */
    BL_BAD_RESET_VEC  = 3,  /**< Reset handler does not point inside the image. */
    BL_BAD_CRC        = 4,  /**< Image CRC32 does not match the recorded value. */
    BL_BAD_SIG        = 5,  /**< Image signature failed ECDSA-P256 verification. */
} BL_StatusTypeDef;

/* ---------------------------------------------------------------------------
 * Public API
 * ---------------------------------------------------------------------------*/

/**
 * @brief  Check whether a valid, authentic application exists at APP_START_ADDRESS.
 *
 * Validates, in order (cheapest first):
 *   1. A metadata record with the correct magic/layout exists at
 *      APP_METADATA_ADDRESS, and its recorded fw_size is within range.
 *   2. The stack pointer (first word) points inside a known-good RAM region.
 *   3. The reset handler (second word) points inside the recorded image bounds.
 *   4. The CRC32 of the recorded fw_size bytes of Flash matches the metadata.
 *   5. The ECDSA-P256 signature over SHA256(fw_version || fw_size || image)
 *      verifies against the embedded public key. This is the secure-boot
 *      guarantee: even an attacker who can write Flash directly cannot produce
 *      an image that passes without the private key.
 *
 * @retval BL_OK             — authentic and intact, safe to jump.
 * @retval BL_NO_APP         — no metadata record found.
 * @retval BL_BAD_SP         — stack pointer outside valid RAM.
 * @retval BL_BAD_RESET_VEC  — reset vector outside the recorded image.
 * @retval BL_BAD_CRC        — image content does not match its recorded CRC32.
 * @retval BL_BAD_SIG        — signature verification failed (not authentic).
 */
BL_StatusTypeDef BL_ValidateApp(void);

/**
 * @brief  De-initialise all bootloader peripherals and jump to the application.
 *
 * Sequence:
 *   1. Disable all IRQs.
 *   2. Reset SysTick.
 *   3. Clear all NVIC enables and pending bits.
 *   4. Relocate SCB->VTOR to APP_START_ADDRESS.
 *   5. Load the application stack pointer.
 *   6. Call the application reset handler — never returns.
 *
 * @note   Call BL_ValidateApp() before this function.
 */
void BL_JumpToApp(void);

/**
 * @brief  Enter password-protected firmware update mode.
 *
 * Prompts for a password over UART (COM1).
 * On success: receives a firmware .bin over UART, erases the application
 * Flash region, programs the new firmware, then reboots.
 * On failure: prints "Access denied" and reboots.
 * Never returns.
 */
void BL_UpdateMode(void);

#ifdef __cplusplus
}
#endif

#endif /* __BOOTLOADER_H */
