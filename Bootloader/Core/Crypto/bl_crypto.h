/**
 ******************************************************************************
 * @file    bl_crypto.h
 * @brief   Firmware authenticity: ECDSA-P256 (secp256r1) over SHA-256.
 *
 * The bootloader holds only the PUBLIC key (baked in at build time via
 * bl_public_key.h). The matching private key lives off-device and is the
 * single root of trust — see docs/SECURE_BOOT.md.
 *
 * Signed message (host and device MUST agree byte-for-byte):
 *
 *     msg = LE32(fw_version) || LE32(fw_size) || image[fw_size]
 *     digest = SHA256(msg)
 *     signature = ECDSA_P256_sign(private_key, digest)   // raw r||s, 64 bytes
 *
 * Binding fw_version and fw_size into the signed message means an attacker
 * cannot replay an old signature against a different version/length.
 ******************************************************************************
 */
#ifndef __BL_CRYPTO_H
#define __BL_CRYPTO_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include "bl_sha256.h"

/** Raw ECDSA-P256 signature size (r||s, big-endian, 32+32). */
#define BL_SIG_SIZE         64U
/** Uncompressed public key size (X||Y, big-endian, no 0x04 prefix). */
#define BL_PUBKEY_SIZE      64U

/**
 * @brief  Begin hashing the signed message: seeds the SHA-256 context with
 *         the LE32(fw_version) || LE32(fw_size) header. Caller then streams
 *         the image bytes with BL_SHA256_Update() and finishes with
 *         BL_SHA256_Final() to obtain the 32-byte digest.
 */
void BL_Crypto_HashStart(BL_SHA256_Ctx *ctx, uint32_t fw_version, uint32_t fw_size);

/**
 * @brief  Convenience one-shot digest for a contiguous image (boot path,
 *         where the image is memory-mapped in Flash).
 */
void BL_Crypto_HashImage(uint32_t fw_version, uint32_t fw_size,
                         const uint8_t *image, uint8_t digest[BL_SHA256_DIGEST_SIZE]);

/**
 * @brief  Verify an ECDSA-P256 signature over the given SHA-256 digest using
 *         the embedded public key.
 * @retval 1 — signature valid (authentic).
 * @retval 0 — signature invalid (reject the image).
 */
int BL_Crypto_VerifyDigest(const uint8_t digest[BL_SHA256_DIGEST_SIZE],
                           const uint8_t signature[BL_SIG_SIZE]);

#ifdef __cplusplus
}
#endif

#endif /* __BL_CRYPTO_H */
