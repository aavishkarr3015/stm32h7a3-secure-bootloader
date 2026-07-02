/**
 ******************************************************************************
 * @file    bl_crypto.c
 * @brief   ECDSA-P256/SHA-256 firmware authenticity glue (verify-only).
 *
 * Wraps the vendored micro-ecc library (Crypto/micro-ecc/). Only the verify
 * path is used on-device; key generation and signing happen off-device, so no
 * RNG needs to be wired up here.
 *
 * Build note: micro-ecc must be compiled with uECC_PLATFORM=uECC_arch_other
 * (i.e. -DuECC_PLATFORM=0) so it uses portable C and pulls in no .inc asm.
 * See docs/SECURE_BOOT.md for the exact STM32CubeIDE settings.
 ******************************************************************************
 */
#include "bl_crypto.h"
#include "micro-ecc/uECC.h"
#include "bl_public_key.h"

void BL_Crypto_HashStart(BL_SHA256_Ctx *ctx, uint32_t fw_version, uint32_t fw_size)
{
    uint8_t hdr[8];
    hdr[0] = (uint8_t)(fw_version);
    hdr[1] = (uint8_t)(fw_version >> 8);
    hdr[2] = (uint8_t)(fw_version >> 16);
    hdr[3] = (uint8_t)(fw_version >> 24);
    hdr[4] = (uint8_t)(fw_size);
    hdr[5] = (uint8_t)(fw_size >> 8);
    hdr[6] = (uint8_t)(fw_size >> 16);
    hdr[7] = (uint8_t)(fw_size >> 24);

    BL_SHA256_Init(ctx);
    BL_SHA256_Update(ctx, hdr, sizeof(hdr));
}

void BL_Crypto_HashImage(uint32_t fw_version, uint32_t fw_size,
                         const uint8_t *image, uint8_t digest[BL_SHA256_DIGEST_SIZE])
{
    BL_SHA256_Ctx ctx;
    BL_Crypto_HashStart(&ctx, fw_version, fw_size);
    BL_SHA256_Update(&ctx, image, fw_size);
    BL_SHA256_Final(&ctx, digest);
}

int BL_Crypto_VerifyDigest(const uint8_t digest[BL_SHA256_DIGEST_SIZE],
                           const uint8_t signature[BL_SIG_SIZE])
{
    return uECC_verify(BL_PUBLIC_KEY,
                       digest, BL_SHA256_DIGEST_SIZE,
                       signature,
                       uECC_secp256r1());
}
