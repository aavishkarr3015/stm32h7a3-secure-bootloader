/**
 ******************************************************************************
 * @file    bootloader.c
 * @brief   Application validation and safe jump for STM32H7A3 bootloader.
 ******************************************************************************
 */

#include "bootloader.h"
#include <stdio.h>
#include <stddef.h>

/* The metadata record is programmed as whole STM32H7 Flash words (16 bytes).
 * If these ever fail, BL_WriteMetadata() would under-/over-run the sector. */
_Static_assert(sizeof(BL_FwMetadata_t) == 96U,
               "BL_FwMetadata_t must be 96 bytes (6 flash words)");
_Static_assert((sizeof(BL_FwMetadata_t) % 16U) == 0U,
               "BL_FwMetadata_t must be a multiple of the 16-byte flash word");
_Static_assert(offsetof(BL_FwMetadata_t, signature) == 32U,
               "signature must start on flash-word boundary (offset 32)");

/* Function pointer type matching a Cortex-M reset handler signature. */
typedef void (*pFunction)(void);

/* ===========================================================================
 * CRC32 (zlib / Ethernet / PNG polynomial 0xEDB88320, reflected,
 * init 0xFFFFFFFF, final XOR 0xFFFFFFFF). Bit-wise (no 1 KB lookup table)
 * so it costs no extra Flash and is trivial to keep bit-exact with the
 * Python flashing tool, which uses zlib.crc32() — the same algorithm.
 * ===========================================================================*/

#define BL_CRC32_INIT  0xFFFFFFFFU

/* Feed 'len' bytes into a running CRC32 calculation. Seed the first call
 * with BL_CRC32_INIT, chain the returned value into subsequent calls, then
 * pass the final value through BL_CRC32_Final(). */
static uint32_t BL_CRC32_Update(uint32_t crc, const uint8_t *data, uint32_t len)
{
    while (len--) {
        crc ^= *data++;
        for (uint8_t bit = 0U; bit < 8U; bit++) {
            crc = (crc & 1U) ? (crc >> 1) ^ 0xEDB88320U : (crc >> 1);
        }
    }
    return crc;
}

static inline uint32_t BL_CRC32_Final(uint32_t crc)
{
    return ~crc;
}

/**
 * @brief  Validate the application image at APP_START_ADDRESS.
 *
 * See bootloader.h for the full description of the five checks performed.
 * Order matters: cheap checks run first so a missing/erased image fails
 * fast without paying for a full-image CRC32 scan or signature verify.
 */
BL_StatusTypeDef BL_ValidateApp(void)
{
    const BL_FwMetadata_t *meta = (const BL_FwMetadata_t *)APP_METADATA_ADDRESS;

    printf("    [chk] reading metadata...\r\n"); fflush(stdout);

    /* Check 1: metadata record present, layout understood, size sane */
    if (meta->magic != BL_FW_METADATA_MAGIC
        || meta->meta_version != BL_FW_METADATA_VERSION) {
        return BL_NO_APP;
    }
    if (meta->fw_size == 0U || meta->fw_size > APP_MAX_FW_SIZE) {
        return BL_NO_APP;
    }
    printf("    [chk] 1/5 metadata OK (fw_size=%lu fw_version=%lu)\r\n",
           meta->fw_size, meta->fw_version); fflush(stdout);

    uint32_t app_sp    = *(__IO uint32_t*) APP_START_ADDRESS;
    uint32_t app_reset = *(__IO uint32_t*)(APP_START_ADDRESS + 4U);

    /* Check 2: stack pointer in valid RAM */
    if (app_sp < VALID_RAM_START || app_sp > VALID_RAM_END) {
        return BL_BAD_SP;
    }
    printf("    [chk] 2/5 SP OK\r\n"); fflush(stdout);

    /* Check 3: reset handler inside the recorded image bounds (mask Thumb bit) */
    uint32_t reset_addr = app_reset & ~0x1U;
    uint32_t app_end     = APP_START_ADDRESS + meta->fw_size;
    if (reset_addr < APP_START_ADDRESS || reset_addr >= app_end) {
        return BL_BAD_RESET_VEC;
    }
    printf("    [chk] 3/5 reset vector OK\r\n"); fflush(stdout);

    /* Check 4: CRC32 over the whole recorded image must match (fast pre-check) */
    printf("    [chk] 4/5 computing CRC32 over %lu bytes...\r\n", meta->fw_size); fflush(stdout);
    uint32_t crc = BL_CRC32_Update(BL_CRC32_INIT,
                                    (const uint8_t *)APP_START_ADDRESS,
                                    meta->fw_size);
    if (BL_CRC32_Final(crc) != meta->crc32) {
        return BL_BAD_CRC;
    }
    printf("    [chk] 4/5 CRC32 OK (0x%08lX)\r\n", BL_CRC32_Final(crc)); fflush(stdout);

    /* Check 5: ECDSA-P256 signature over SHA256(fw_version || fw_size || image).
     * The image is memory-mapped in Flash, so it can be hashed in one pass.
     * This is the secure-boot guarantee — an attacker who can write Flash still
     * cannot forge an image that verifies without the private key. */
    printf("    [chk] 5/5 hashing image for signature check...\r\n"); fflush(stdout);
    uint8_t digest[BL_SHA256_DIGEST_SIZE];
    BL_Crypto_HashImage(meta->fw_version, meta->fw_size,
                        (const uint8_t *)APP_START_ADDRESS, digest);
    printf("    [chk] 5/5 hash done, digest[0..3]=%02X%02X%02X%02X, verifying ECDSA...\r\n",
           digest[0], digest[1], digest[2], digest[3]); fflush(stdout);
    if (BL_Crypto_VerifyDigest(digest, meta->signature) != 1) {
        return BL_BAD_SIG;
    }
    printf("    [chk] 5/5 ECDSA verify OK\r\n"); fflush(stdout);

    return BL_OK;
}

/**
 * @brief  Jump to the application.
 *
 * This function never returns once a valid application is present.
 * The caller must have already called BL_ValidateApp().
 */
void BL_JumpToApp(void)
{
    uint32_t  app_sp            = *(__IO uint32_t*) APP_START_ADDRESS;
    pFunction app_reset_handler = (pFunction)(*(__IO uint32_t*)(APP_START_ADDRESS + 4U));

    /* --- 1. Disable all interrupts ----------------------------------------*/
    __disable_irq();

    /* --- 2. Reset SysTick so the application starts with a clean timer -----*/
    SysTick->CTRL = 0U;
    SysTick->LOAD = 0U;
    SysTick->VAL  = 0U;

    /* --- 3. Disable and clear all NVIC interrupt enables / pending bits ----*/
    /*        STM32H7A3 has up to 150 external IRQs → 5 full 32-bit words     */
    for (uint8_t i = 0U; i < 8U; i++) {
        NVIC->ICER[i] = 0xFFFFFFFFU;   /* disable */
        NVIC->ICPR[i] = 0xFFFFFFFFU;   /* clear pending */
    }

    /* --- 4. Ensure all outstanding memory accesses complete ----------------*/
    __DSB();
    __ISB();

    /* --- 5. Relocate the vector table to the application -------------------*/
    /*        VTOR must be 512-byte aligned (next power-of-2 ≥ vector table   */
    /*        size). 0x08020000 satisfies this easily.                        */
    SCB->VTOR = APP_START_ADDRESS;
    __DSB();

    /* --- 6. Set the Main Stack Pointer to the application's stack ----------*/
    __set_MSP(app_sp);

    /* --- 7. Re-enable interrupts for the application -----------------------*/
    __enable_irq();

    /* --- 8. Jump — this never returns --------------------------------------*/
    app_reset_handler();

    /* Unreachable — silence compiler warnings */
    while (1) {}
}

/* ===========================================================================
 * Firmware Update Mode
 * ===========================================================================*/

/* Read 'len' raw bytes directly from UART registers — bypasses HAL state
 * machine entirely (HAL_UART_Receive gets stuck after overrun errors caused
 * by printf-while-listening race conditions). Returns HAL_OK or HAL_TIMEOUT. */
static HAL_StatusTypeDef BL_UART_ReadRaw(uint8_t *data, uint32_t len, uint32_t timeout_ms)
{
    USART_TypeDef *uart = hcom_uart[COM1].Instance;
    uint32_t received = 0U;

    while (received < len) {
        uint32_t t0 = HAL_GetTick();

        while (!(uart->ISR & USART_ISR_RXNE_RXFNE)) {
            if (uart->ISR & USART_ISR_ORE) {
                uart->ICR = USART_ICR_ORECF;
                (void)uart->RDR;
            }
            if ((HAL_GetTick() - t0) >= timeout_ms) {
                return HAL_TIMEOUT;
            }
        }

        data[received++] = (uint8_t)(uart->RDR & 0xFFU);
    }
    return HAL_OK;
}

/* Read one line directly from UART registers — bypasses HAL state machine
 * which gets stuck after overrun errors during printf operations.
 * Polls RXNE bit directly, clears ORE inline. Timeout per character = BL_AUTH_TIMEOUT_MS. */
static void BL_ReadPassword(char *buf, uint32_t max_len)
{
    USART_TypeDef *uart = hcom_uart[COM1].Instance;
    uint32_t i = 0U;

    /* Clear all clearable UART error flags and drain the ENTIRE RX FIFO —
     * a leftover byte (e.g. stray \r\n from a previous attempt) sitting
     * behind the front of the FIFO would otherwise be read as an
     * immediate line terminator, producing a false empty password. */
    uart->ICR = USART_ICR_PECF | USART_ICR_FECF | USART_ICR_NECF
              | USART_ICR_ORECF | USART_ICR_IDLECF | USART_ICR_TCCF;
    while (uart->ISR & USART_ISR_RXNE_RXFNE) {
        (void)uart->RDR;   /* discard all stale bytes */
    }

    while (i < (max_len - 1U)) {
        uint32_t t0 = HAL_GetTick();

        /* Poll until a byte arrives or timeout */
        while (!(uart->ISR & USART_ISR_RXNE_RXFNE)) {
            if (uart->ISR & USART_ISR_ORE) {
                uart->ICR = USART_ICR_ORECF;
                (void)uart->RDR;
            }
            if ((HAL_GetTick() - t0) >= BL_AUTH_TIMEOUT_MS) {
                goto done;
            }
        }

        uint8_t ch = (uint8_t)(uart->RDR & 0xFFU);

        if (ch == '\r' || ch == '\n') { break; }
        if ((ch == '\b' || ch == 127U) && i > 0U) {
            i--;
            printf("\b \b");
            continue;
        }
        buf[i++] = (char)ch;
        printf("*");
    }
done:
    buf[i] = '\0';
    printf("\r\n");
}

/* Erase every Flash sector belonging to the application region, including the
 * trailing metadata sector. The application region spans BOTH Flash banks on
 * this dual-bank device (Bank 1 sectors 16-127, then all of Bank 2) — sector
 * numbering is bank-relative, so this requires two separate erase calls.
 * Getting this wrong (erasing only one bank) silently leaves the other bank's
 * sectors unerased; later programming into unerased Flash there produces an
 * uncorrectable ECC error on readback rather than a clean failure.
 *
 * Erasing the metadata sector up front means that if power is lost or the
 * link drops anywhere before BL_WriteMetadata() runs, the board comes back up
 * with BL_NO_APP rather than booting into a half-written image. */
static HAL_StatusTypeDef BL_EraseApp(void)
{
    FLASH_EraseInitTypeDef erase = {
        .TypeErase    = FLASH_TYPEERASE_SECTORS,
        .VoltageRange = 0U,   /* H7A3 has no PSIZE bit — ignored by HAL */
    };
    uint32_t page_error = 0U;
    HAL_StatusTypeDef status;

    HAL_FLASH_Unlock();

    erase.Banks     = FLASH_BANK_1;
    erase.Sector    = APP_BANK1_SECTOR_START;
    erase.NbSectors = APP_BANK1_SECTOR_COUNT;
    status = HAL_FLASHEx_Erase(&erase, &page_error);
    if (status != HAL_OK) {
        HAL_FLASH_Lock();
        return status;
    }

    erase.Banks     = FLASH_BANK_2;
    erase.Sector    = 0U;
    erase.NbSectors = APP_BANK2_SECTOR_COUNT;
    status = HAL_FLASHEx_Erase(&erase, &page_error);

    HAL_FLASH_Lock();
    return status;
}

/* Read the currently-installed firmware version, used as the anti-rollback
 * floor. Returns 0 if there is no valid metadata record (fresh/erased device). */
static uint32_t BL_InstalledVersion(void)
{
    const BL_FwMetadata_t *meta = (const BL_FwMetadata_t *)APP_METADATA_ADDRESS;
    if (meta->magic == BL_FW_METADATA_MAGIC
        && meta->meta_version == BL_FW_METADATA_VERSION) {
        return meta->fw_version;
    }
    return 0U;
}

/* Write the firmware metadata record to the dedicated metadata sector. Must
 * only be called after the full image has been received AND both its CRC32
 * and ECDSA signature have been verified — this write is what "activates" the
 * new image for BL_ValidateApp() on the next boot.
 *
 * The record is 96 bytes = 6 STM32H7 Flash words (16 bytes each); program them
 * one word at a time. The RAM source is 16-byte aligned as the H7 flash
 * programmer requires. */
static HAL_StatusTypeDef BL_WriteMetadata(uint32_t fw_size, uint32_t fw_version,
                                          uint32_t crc32, const uint8_t signature[BL_SIG_SIZE])
{
    static BL_FwMetadata_t meta __attribute__((aligned(16)));
    memset(&meta, 0xFF, sizeof(meta));   /* reserved fields read back as erased */
    meta.magic        = BL_FW_METADATA_MAGIC;
    meta.meta_version = BL_FW_METADATA_VERSION;
    meta.fw_size      = fw_size;
    meta.fw_version   = fw_version;
    meta.crc32        = crc32;
    memcpy(meta.signature, signature, BL_SIG_SIZE);

    const uint8_t *src = (const uint8_t *)&meta;
    for (uint32_t off = 0U; off < sizeof(meta); off += 16U) {
        HAL_StatusTypeDef status = HAL_FLASH_Program(FLASH_TYPEPROGRAM_FLASHWORD,
                                                      APP_METADATA_ADDRESS + off,
                                                      (uint32_t)(src + off));
        if (status != HAL_OK) {
            return status;
        }
    }
    return HAL_OK;
}

/* Receive firmware over UART and program it to Flash starting at APP_START_ADDRESS.
 *
 * Wire protocol — each header field is prompt-gated: the board prints a
 * "Waiting for X" line and flushes it, and only then does the PC transmit that
 * field. This UART has no usable RX FIFO, so a byte arriving while a (slow,
 * char-by-char) printf() is in flight would be lost to an overrun; the prompt
 * contract guarantees the PC stays silent until the board is actually polling.
 * Fields, numeric ones little-endian:
 *
 *     size(4)  version(4)  crc32(4)  signature(64)   then   image[size]
 *
 * The image is committed (metadata written) only after BOTH the CRC32 matches
 * AND the ECDSA-P256 signature over SHA256(version || size || image) verifies
 * against the embedded public key. Anti-rollback: the claimed version must be
 * >= the installed version, checked BEFORE erase so a downgrade attempt cannot
 * destroy a good image. */
static void BL_ReceiveAndFlash(void)
{
    static uint8_t chunk[BL_CHUNK_SIZE] __attribute__((aligned(16)));
    uint32_t fw_size      = 0U;
    uint32_t fw_version   = 0U;
    uint32_t expected_crc = 0U;
    uint8_t  signature[BL_SIG_SIZE];
    USART_TypeDef *uart = hcom_uart[COM1].Instance;

    /* Drain anything still sitting in the RX path first — notably the '\n' the
     * PC sends right after the password's '\r'. Left there it would become the
     * first byte of the size word and corrupt it. Race-free: the PC waits for
     * the size prompt below before it transmits. */
    uart->ICR = USART_ICR_ORECF;
    while (uart->ISR & USART_ISR_RXNE_RXFNE) { (void)uart->RDR; }

    /* --- 1. Receive header: size, version, crc32, signature ---------------- */
    printf("  Waiting for firmware size...\r\n");
    fflush(stdout);
    if (BL_UART_ReadRaw((uint8_t *)&fw_size, 4U, 10000U) != HAL_OK
        || fw_size == 0U || fw_size > APP_MAX_FW_SIZE) {
        printf("  [FAIL] Bad size. Rebooting.\r\n");
        HAL_Delay(1000U);
        HAL_NVIC_SystemReset();
    }
    printf("  Firmware size : %lu bytes\r\n", fw_size);

    printf("  Waiting for version...\r\n");
    fflush(stdout);
    if (BL_UART_ReadRaw((uint8_t *)&fw_version, 4U, 10000U) != HAL_OK) {
        printf("  [FAIL] Bad version header. Rebooting.\r\n");
        HAL_Delay(1000U);
        HAL_NVIC_SystemReset();
    }
    printf("  Firmware version : %lu\r\n", fw_version);

    printf("  Waiting for CRC32...\r\n");
    fflush(stdout);
    if (BL_UART_ReadRaw((uint8_t *)&expected_crc, 4U, 10000U) != HAL_OK) {
        printf("  [FAIL] Bad CRC32 header. Rebooting.\r\n");
        HAL_Delay(1000U);
        HAL_NVIC_SystemReset();
    }
    printf("  Expected CRC32 : 0x%08lX\r\n", expected_crc);

    printf("  Waiting for signature...\r\n");
    fflush(stdout);
    if (BL_UART_ReadRaw(signature, BL_SIG_SIZE, 10000U) != HAL_OK) {
        printf("  [FAIL] Bad signature header. Rebooting.\r\n");
        HAL_Delay(1000U);
        HAL_NVIC_SystemReset();
    }
    printf("  Signature received (%u bytes).\r\n", (unsigned)BL_SIG_SIZE);

    /* --- 2. Anti-rollback: reject a downgrade BEFORE erasing anything ------- */
    uint32_t installed = BL_InstalledVersion();
    if (fw_version < installed) {
        printf("  [FAIL] Rollback blocked: v%lu < installed v%lu. Rebooting.\r\n",
               fw_version, installed);
        BSP_LED_On(LED_RED);
        HAL_Delay(2000U);
        HAL_NVIC_SystemReset();
        while (1) {}
    }

    /* --- 3. Erase application Flash (code sectors + metadata sector) -------- */
    printf("  Erasing Flash (Bank 1 + Bank 2)...\r\n");
    if (BL_EraseApp() != HAL_OK) {
        printf("  [FAIL] Erase error. Rebooting.\r\n");
        HAL_Delay(1000U);
        HAL_NVIC_SystemReset();
        while (1) {}
    }
    printf("  Flash erased.\r\n");

    /* --- 4. Signal PC to start sending ------------------------------------- */
    printf("  READY\r\n");   /* Python script waits for this exact word */

    /* --- 5. Receive chunks; program; accumulate CRC32 and SHA-256 ---------- */
    HAL_FLASH_Unlock();

    uint32_t addr        = APP_START_ADDRESS;
    uint32_t received    = 0U;
    uint32_t running_crc = BL_CRC32_INIT;
    BL_SHA256_Ctx sha;
    BL_Crypto_HashStart(&sha, fw_version, fw_size);   /* seeds version||size */

    while (received < fw_size) {
        uint32_t to_recv = fw_size - received;
        if (to_recv > BL_CHUNK_SIZE) { to_recv = BL_CHUNK_SIZE; }

        /* Pad to 16-byte boundary (STM32H7A3 flash word = 128 bits = 16 bytes) */
        uint32_t padded = (to_recv + 15U) & ~15U;
        memset(chunk, 0xFF, padded);

        if (BL_UART_ReadRaw(chunk, to_recv, 5000U) != HAL_OK) {
            HAL_FLASH_Lock();
            printf("  [FAIL] UART timeout. Rebooting.\r\n");
            HAL_Delay(1000U);
            HAL_NVIC_SystemReset();
        }

        /* CRC32 and SHA-256 cover only the real bytes, never the 0xFF padding */
        running_crc = BL_CRC32_Update(running_crc, chunk, to_recv);
        BL_SHA256_Update(&sha, chunk, to_recv);

        /* Program 16 bytes at a time */
        for (uint32_t i = 0U; i < padded; i += 16U) {
            if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_FLASHWORD,
                                  addr + i,
                                  (uint32_t)(chunk + i)) != HAL_OK) {
                HAL_FLASH_Lock();
                printf("  [FAIL] Flash write error at 0x%08lX\r\n", addr + i);
                HAL_Delay(1000U);
                HAL_NVIC_SystemReset();
            }
        }

        addr     += padded;
        received += to_recv;
        printf("  %lu / %lu bytes\r\n", received, fw_size);
    }

    /* --- 6. Verify CRC32 (fast) then the ECDSA signature (authenticity) ----- */
    uint32_t actual_crc = BL_CRC32_Final(running_crc);
    printf("  Actual CRC32   : 0x%08lX\r\n", actual_crc);
    if (actual_crc != expected_crc) {
        HAL_FLASH_Lock();
        printf("  [FAIL] CRC32 mismatch — image NOT activated. Rebooting.\r\n");
        BSP_LED_On(LED_RED);
        HAL_Delay(2000U);
        HAL_NVIC_SystemReset();
        while (1) {}
    }

    uint8_t digest[BL_SHA256_DIGEST_SIZE];
    BL_SHA256_Final(&sha, digest);
    printf("  Verifying signature...\r\n");
    if (BL_Crypto_VerifyDigest(digest, signature) != 1) {
        HAL_FLASH_Lock();
        printf("  [FAIL] Signature INVALID — image NOT activated. Rebooting.\r\n");
        BSP_LED_On(LED_RED);
        HAL_Delay(2000U);
        HAL_NVIC_SystemReset();
        while (1) {}
    }
    printf("  [OK] Signature verified.\r\n");

    /* --- 7. Commit: write metadata. This single write makes the image
     *        bootable on the next reset; until now the metadata sector has
     *        stayed erased (== "no app"), so any earlier failure leaves the
     *        board safely appless rather than booting a half-written image. -- */
    if (BL_WriteMetadata(fw_size, fw_version, actual_crc, signature) != HAL_OK) {
        HAL_FLASH_Lock();
        printf("  [FAIL] Could not write metadata. Rebooting.\r\n");
        HAL_Delay(1000U);
        HAL_NVIC_SystemReset();
        while (1) {}
    }

    HAL_FLASH_Lock();

    printf("\r\n  [OK] Firmware flashed, verified and authenticated successfully!\r\n");
    printf("  Rebooting in 2 seconds...\r\n");
    BSP_LED_On(LED_GREEN);
    HAL_Delay(2000U);
    HAL_NVIC_SystemReset();
    while (1) {}
}

void BL_UpdateMode(void)
{
    char pw[32] = {0};

    BSP_LED_On(LED_YELLOW);

    printf("\r\n============================================\r\n");
    printf("  FIRMWARE UPDATE MODE\r\n");
    printf("============================================\r\n");
    printf("  Enter password: ");
    fflush(stdout);

    BL_ReadPassword(pw, sizeof(pw));

    /* Constant-time-ish compare: the password is only a coarse "who may attempt
     * an update" gate — the real authenticity control is the ECDSA signature on
     * the image, so a timing side-channel here is low value. We still avoid the
     * old debug print that echoed the received password back over UART. */
    if (strcmp(pw, BL_UPDATE_PASSWORD) != 0) {
        printf("  [FAIL] Wrong password. Access denied.\r\n");
        /* Wipe the attempt from RAM so it can't be recovered later. */
        memset(pw, 0, sizeof(pw));
        BSP_LED_Off(LED_YELLOW);
        BSP_LED_On(LED_RED);
        HAL_Delay(2000U);
        HAL_NVIC_SystemReset();
        while (1) {}
    }
    memset(pw, 0, sizeof(pw));

    printf("  [OK] Password accepted.\r\n");
    BSP_LED_Off(LED_YELLOW);
    BSP_LED_On(LED_GREEN);

    BL_ReceiveAndFlash();   /* never returns */
}
