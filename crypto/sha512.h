/* SHA-512 (FIPS 180-4), freestanding, streaming. Written for
 * Tushi OS NEXT (M11 Ed25519 update signatures); no libc, no heap. */
#ifndef TUSHI_CRYPTO_SHA512_H
#define TUSHI_CRYPTO_SHA512_H

#include <stdint.h>
#include <stddef.h>

#define SHA512_DIGEST_SIZE 64u
#define SHA512_BLOCK_SIZE 128u

typedef struct {
    uint64_t h[8];
    uint8_t block[SHA512_BLOCK_SIZE];
    uint64_t block_len;
    uint64_t total_len;
} sha512_ctx_t;

void sha512_init(sha512_ctx_t *ctx);
void sha512_update(sha512_ctx_t *ctx, const void *data, uint64_t len);
void sha512_final(sha512_ctx_t *ctx, uint8_t out[SHA512_DIGEST_SIZE]);
void sha512_oneshot(const void *data, uint64_t len,
                    uint8_t out[SHA512_DIGEST_SIZE]);

#endif
