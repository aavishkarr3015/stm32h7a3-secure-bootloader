/**
 ******************************************************************************
 * @file    bl_sha256.h
 * @brief   Minimal, self-contained SHA-256 (FIPS 180-4) for the bootloader.
 *
 * Used to hash the firmware image before ECDSA-P256 signature verification.
 * Streaming API so the image can be hashed chunk-by-chunk as it arrives over
 * UART (update path) or block-by-block out of Flash (boot path), without ever
 * buffering the whole image in RAM.
 ******************************************************************************
 */
#ifndef __BL_SHA256_H
#define __BL_SHA256_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <stddef.h>

#define BL_SHA256_DIGEST_SIZE   32U
#define BL_SHA256_BLOCK_SIZE    64U

typedef struct {
    uint32_t state[8];                    /**< Intermediate hash state (H0..H7). */
    uint64_t bitlen;                      /**< Total message length in bits.     */
    uint8_t  buffer[BL_SHA256_BLOCK_SIZE];/**< Partial-block buffer.              */
    uint32_t buflen;                      /**< Bytes currently in buffer.         */
} BL_SHA256_Ctx;

void BL_SHA256_Init(BL_SHA256_Ctx *ctx);
void BL_SHA256_Update(BL_SHA256_Ctx *ctx, const uint8_t *data, uint32_t len);
void BL_SHA256_Final(BL_SHA256_Ctx *ctx, uint8_t digest[BL_SHA256_DIGEST_SIZE]);

#ifdef __cplusplus
}
#endif

#endif /* __BL_SHA256_H */
