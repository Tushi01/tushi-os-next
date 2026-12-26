/* DRBG core for the kernel randomness subsystem (track E
 * hardening). Pure and host-testable: no globals, no hardware.
 * kernel/random.c owns entropy collection (RDSEED/RDRAND when
 * CPUID advertises them, TSC/IRQ jitter otherwise) and feeds
 * this state machine; the security claim of the output is
 * exactly the entropy of the seed material, declared at boot
 * and in SECURITY.md -- this file only guarantees that a good
 * seed yields a good stream and that reseeding/forward
 * secrecy behave.
 *
 * Construction: HMAC-SHA256 counter DRBG. Each 32-byte block
 * is HMAC(key, "out" || counter); the key is then ratcheted
 * forward (key = HMAC(key, "rekey" || counter)) so a later
 * state compromise does not reveal earlier output. Reseed
 * mixes fresh entropy into the key: key = HMAC(key,
 * "reseed" || entropy). */
#ifndef TUSHI_KERNEL_RANDOM_CORE_H
#define TUSHI_KERNEL_RANDOM_CORE_H

#include <stdint.h>
#include <stddef.h>
#include "sha256.h"

typedef struct {
    uint8_t key[32];
    uint64_t counter;
    int seeded;
    uint8_t block[32]; /* leftover output, served first */
    uint32_t block_pos; /* 32 = empty */
} drbg_t;

static inline void drbg_wipe(void *p, uint64_t n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    for (uint64_t i = 0; i < n; i++)
        v[i] = 0;
}

static inline void drbg_put_u64le(uint8_t out[8], uint64_t v)
{
    for (int i = 0; i < 8; i++)
        out[i] = (uint8_t)(v >> (8 * i));
}

/* Initial seed from entropy material of any length. The
 * caller declares how much entropy it believes the material
 * carries; hashing cannot create entropy that is not there. */
static inline void drbg_seed(drbg_t *d, const void *entropy,
                             uint64_t len)
{
    sha256_t h;
    sha256_init(&h);
    sha256_update(&h, "tushi-drbg-seed-v1", 18);
    sha256_update(&h, entropy, len);
    sha256_final(&h, d->key);
    d->counter = 0;
    d->seeded = 1;
    d->block_pos = 32;
}

/* Mix additional entropy into a live DRBG. */
static inline void drbg_reseed(drbg_t *d, const void *entropy,
                               uint64_t len)
{
    if (!d->seeded) {
        drbg_seed(d, entropy, len);
        return;
    }
    hmac_sha256_ctx_t h;
    uint8_t next[32];
    hmac_sha256_init(&h, d->key, 32);
    hmac_sha256_update(&h, "reseed", 6);
    hmac_sha256_update(&h, entropy, len);
    hmac_sha256_final(&h, next);
    for (int i = 0; i < 32; i++)
        d->key[i] = next[i];
    drbg_wipe(next, sizeof(next));
    d->block_pos = 32; /* pre-reseed leftover is dropped */
}

static inline void drbg_fill(drbg_t *d, void *buf, uint64_t len)
{
    uint8_t *out = (uint8_t *)buf;
    uint64_t done = 0;
    while (done < len) {
        if (d->block_pos >= 32) {
            uint8_t ctr[8];
            drbg_put_u64le(ctr, d->counter);
            hmac_sha256_ctx_t h;
            hmac_sha256_init(&h, d->key, 32);
            hmac_sha256_update(&h, "out", 3);
            hmac_sha256_update(&h, ctr, 8);
            hmac_sha256_final(&h, d->block);
            /* Ratchet: old key material is gone before the
             * block is handed out. */
            uint8_t next[32];
            hmac_sha256_init(&h, d->key, 32);
            hmac_sha256_update(&h, "rekey", 5);
            hmac_sha256_update(&h, ctr, 8);
            hmac_sha256_final(&h, next);
            for (int i = 0; i < 32; i++)
                d->key[i] = next[i];
            drbg_wipe(next, sizeof(next));
            d->counter++;
            d->block_pos = 0;
        }
        uint64_t chunk = len - done;
        uint64_t avail = 32 - d->block_pos;
        if (chunk > avail)
            chunk = avail;
        for (uint64_t i = 0; i < chunk; i++)
            out[done + i] = d->block[d->block_pos + i];
        d->block_pos += (uint32_t)chunk;
        if (d->block_pos >= 32)
            drbg_wipe(d->block, sizeof(d->block));
        done += chunk;
    }
}

/* Uniform draw in [0, bound) from a caller-supplied stream of
 * random words, by masked rejection (no modulo bias). The
 * word source is a callback so the host test can drive it
 * deterministically. bound 0 or 1 returns 0. */
static inline uint64_t drbg_below(uint64_t (*next_word)(void *ctx),
                                  void *ctx, uint64_t bound)
{
    if (bound <= 1)
        return 0;
    uint64_t mask = bound - 1;
    mask |= mask >> 1;
    mask |= mask >> 2;
    mask |= mask >> 4;
    mask |= mask >> 8;
    mask |= mask >> 16;
    mask |= mask >> 32;
    for (;;) {
        uint64_t v = next_word(ctx) & mask;
        if (v < bound)
            return v;
    }
}

/* Whole bits of entropy in a uniform choice among `slots`
 * page slots (ASLR placement): floor(log2(slots)). */
static inline int aslr_entropy_bits(uint64_t slots)
{
    int bits = 0;
    while (slots > 1) {
        slots >>= 1;
        bits++;
    }
    return bits;
}

#endif /* TUSHI_KERNEL_RANDOM_CORE_H */
