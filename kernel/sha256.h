/* SHA-256 (FIPS 180-4) and HMAC-SHA256 (RFC 2104), own implementation.
 *
 * Pure module: no libc, no malloc, no globals. Usable in the kernel,
 * in ring-3 programs (installer/updater) and in host tests. The caller
 * owns the context; contexts are not shared between concurrent users
 * (one context per stream). Not constant-time with respect to the
 * message length (the length is public in our uses); the compression
 * function itself has no secret-dependent branches or table lookups.
 */
#ifndef TUSHI_KERNEL_SHA256_H
#define TUSHI_KERNEL_SHA256_H

#include <stdint.h>
#include <stddef.h>

#define SHA256_DIGEST_SIZE 32u
#define SHA256_BLOCK_SIZE  64u

typedef struct sha256 {
    uint32_t state[8];
    uint64_t total_len;              /* message bytes fed so far */
    uint8_t block[SHA256_BLOCK_SIZE];
    uint32_t block_len;              /* valid bytes in block, < 64 */
} sha256_t;

void sha256_init(sha256_t *ctx);
void sha256_update(sha256_t *ctx, const void *data, uint64_t len);
/* Writes the 32-byte digest and wipes the context. */
void sha256_final(sha256_t *ctx, uint8_t digest[SHA256_DIGEST_SIZE]);

/* One-shot convenience. data may be NULL only when len == 0. */
void sha256_oneshot(const void *data, uint64_t len,
                    uint8_t digest[SHA256_DIGEST_SIZE]);

/* HMAC-SHA256 (RFC 2104). Keys longer than the 64-byte block are
 * hashed first, per spec. key/data may be NULL only when the matching
 * length is 0. */
void hmac_sha256(const void *key, uint64_t key_len,
                 const void *data, uint64_t data_len,
                 uint8_t digest[SHA256_DIGEST_SIZE]);

/* Streaming HMAC for payloads that do not fit in one buffer (e.g. an
 * update package read sector by sector). */
typedef struct hmac_sha256_ctx {
    sha256_t inner;
    uint8_t opad[SHA256_BLOCK_SIZE];
} hmac_sha256_ctx_t;

void hmac_sha256_init(hmac_sha256_ctx_t *ctx, const void *key,
                      uint64_t key_len);
void hmac_sha256_update(hmac_sha256_ctx_t *ctx, const void *data,
                        uint64_t len);
/* Writes the 32-byte MAC and wipes the context. */
void hmac_sha256_final(hmac_sha256_ctx_t *ctx,
                       uint8_t digest[SHA256_DIGEST_SIZE]);

#endif /* TUSHI_KERNEL_SHA256_H */
