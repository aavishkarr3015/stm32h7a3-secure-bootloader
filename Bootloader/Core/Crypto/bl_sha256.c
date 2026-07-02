/**
 ******************************************************************************
 * @file    bl_sha256.c
 * @brief   SHA-256 (FIPS 180-4). Public-domain style reference implementation.
 *
 * Deliberately simple and branch-light rather than fast: it runs at most once
 * per boot over the application image (tens of KB to ~1.9 MB) and is dwarfed
 * by the Flash read time. Verified against the FIPS 180-2 test vectors
 * ("abc" -> ba7816bf...; "" -> e3b0c442...).
 ******************************************************************************
 */
#include "bl_sha256.h"
#include <string.h>

#define ROTR(x, n)  (((x) >> (n)) | ((x) << (32 - (n))))
#define CH(x, y, z)  (((x) & (y)) ^ (~(x) & (z)))
#define MAJ(x, y, z) (((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))
#define BSIG0(x)    (ROTR(x, 2)  ^ ROTR(x, 13) ^ ROTR(x, 22))
#define BSIG1(x)    (ROTR(x, 6)  ^ ROTR(x, 11) ^ ROTR(x, 25))
#define SSIG0(x)    (ROTR(x, 7)  ^ ROTR(x, 18) ^ ((x) >> 3))
#define SSIG1(x)    (ROTR(x, 17) ^ ROTR(x, 19) ^ ((x) >> 10))

static const uint32_t K[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
    0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
    0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
    0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

static void sha256_compress(uint32_t state[8], const uint8_t block[64])
{
    uint32_t w[64];
    uint32_t a, b, c, d, e, f, g, h;

    for (uint32_t i = 0U; i < 16U; i++) {
        w[i] = ((uint32_t)block[i * 4U]     << 24) |
               ((uint32_t)block[i * 4U + 1U] << 16) |
               ((uint32_t)block[i * 4U + 2U] << 8)  |
               ((uint32_t)block[i * 4U + 3U]);
    }
    for (uint32_t i = 16U; i < 64U; i++) {
        w[i] = SSIG1(w[i - 2U]) + w[i - 7U] + SSIG0(w[i - 15U]) + w[i - 16U];
    }

    a = state[0]; b = state[1]; c = state[2]; d = state[3];
    e = state[4]; f = state[5]; g = state[6]; h = state[7];

    for (uint32_t i = 0U; i < 64U; i++) {
        uint32_t t1 = h + BSIG1(e) + CH(e, f, g) + K[i] + w[i];
        uint32_t t2 = BSIG0(a) + MAJ(a, b, c);
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }

    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

void BL_SHA256_Init(BL_SHA256_Ctx *ctx)
{
    ctx->state[0] = 0x6a09e667U; ctx->state[1] = 0xbb67ae85U;
    ctx->state[2] = 0x3c6ef372U; ctx->state[3] = 0xa54ff53aU;
    ctx->state[4] = 0x510e527fU; ctx->state[5] = 0x9b05688cU;
    ctx->state[6] = 0x1f83d9abU; ctx->state[7] = 0x5be0cd19U;
    ctx->bitlen   = 0U;
    ctx->buflen   = 0U;
}

void BL_SHA256_Update(BL_SHA256_Ctx *ctx, const uint8_t *data, uint32_t len)
{
    ctx->bitlen += (uint64_t)len * 8U;

    /* Top up a partial block first. */
    if (ctx->buflen > 0U) {
        uint32_t need = BL_SHA256_BLOCK_SIZE - ctx->buflen;
        uint32_t take = (len < need) ? len : need;
        memcpy(&ctx->buffer[ctx->buflen], data, take);
        ctx->buflen += take;
        data += take;
        len  -= take;
        if (ctx->buflen == BL_SHA256_BLOCK_SIZE) {
            sha256_compress(ctx->state, ctx->buffer);
            ctx->buflen = 0U;
        }
    }

    /* Process whole blocks straight from the input. */
    while (len >= BL_SHA256_BLOCK_SIZE) {
        sha256_compress(ctx->state, data);
        data += BL_SHA256_BLOCK_SIZE;
        len  -= BL_SHA256_BLOCK_SIZE;
    }

    /* Stash any remainder. */
    if (len > 0U) {
        memcpy(ctx->buffer, data, len);
        ctx->buflen = len;
    }
}

void BL_SHA256_Final(BL_SHA256_Ctx *ctx, uint8_t digest[BL_SHA256_DIGEST_SIZE])
{
    uint64_t bitlen = ctx->bitlen;

    /* Append 0x80 then pad with zeros until 8 bytes short of a block boundary. */
    ctx->buffer[ctx->buflen++] = 0x80U;
    if (ctx->buflen > (BL_SHA256_BLOCK_SIZE - 8U)) {
        while (ctx->buflen < BL_SHA256_BLOCK_SIZE) {
            ctx->buffer[ctx->buflen++] = 0x00U;
        }
        sha256_compress(ctx->state, ctx->buffer);
        ctx->buflen = 0U;
    }
    while (ctx->buflen < (BL_SHA256_BLOCK_SIZE - 8U)) {
        ctx->buffer[ctx->buflen++] = 0x00U;
    }

    /* Append the 64-bit big-endian message length. */
    for (int32_t i = 7; i >= 0; i--) {
        ctx->buffer[ctx->buflen++] = (uint8_t)(bitlen >> (i * 8));
    }
    sha256_compress(ctx->state, ctx->buffer);

    /* Output big-endian. */
    for (uint32_t i = 0U; i < 8U; i++) {
        digest[i * 4U]      = (uint8_t)(ctx->state[i] >> 24);
        digest[i * 4U + 1U] = (uint8_t)(ctx->state[i] >> 16);
        digest[i * 4U + 2U] = (uint8_t)(ctx->state[i] >> 8);
        digest[i * 4U + 3U] = (uint8_t)(ctx->state[i]);
    }
}
