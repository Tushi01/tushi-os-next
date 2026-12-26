/* Track E hardening host tests: DRBG core (kernel/
 * random_core.h) -- determinism under a fixed seed, stream
 * divergence across seeds, forward ratchet (replaying the
 * same seed material as a reseed does not reproduce the
 * stream), reseed changes output, odd lengths, masked-
 * rejection draw bounds, ASLR entropy-bits accounting.
 * Entropy quality itself is a hardware property, declared
 * at boot, not something a host test can prove. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "random_core.h"

static int pass, fail;
#define CHECK(cond, name) do { \
    if (cond) { pass++; } \
    else { fail++; printf("FAIL %s\n", name); } \
} while (0)

static const uint8_t SEED_A[32] = {
    0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
    0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff,
    0x0f, 0x1e, 0x2d, 0x3c, 0x4b, 0x5a, 0x69, 0x78,
    0x87, 0x96, 0xa5, 0xb4, 0xc3, 0xd2, 0xe1, 0xf0,
};

static void test_drbg(void)
{
    drbg_t a, b;
    uint8_t out_a[96], out_b[96];
    drbg_seed(&a, SEED_A, sizeof(SEED_A));
    drbg_seed(&b, SEED_A, sizeof(SEED_A));
    drbg_fill(&a, out_a, sizeof(out_a));
    drbg_fill(&b, out_b, sizeof(out_b));
    CHECK(memcmp(out_a, out_b, sizeof(out_a)) == 0,
          "drbg deterministic under fixed seed");
    CHECK(memcmp(out_a, out_a + 32, 32) != 0 &&
          memcmp(out_a + 32, out_a + 64, 32) != 0,
          "drbg blocks differ (counter+ratchet)");

    uint8_t seed_c[32];
    memcpy(seed_c, SEED_A, 32);
    seed_c[0] ^= 1;
    drbg_t c;
    uint8_t out_c[32];
    drbg_seed(&c, seed_c, sizeof(seed_c));
    drbg_fill(&c, out_c, sizeof(out_c));
    CHECK(memcmp(out_a, out_c, 32) != 0,
          "drbg one-bit seed change diverges");

    /* Odd length + split fills equal one big fill. */
    drbg_t d, e;
    uint8_t whole[100], split[100];
    drbg_seed(&d, SEED_A, sizeof(SEED_A));
    drbg_seed(&e, SEED_A, sizeof(SEED_A));
    drbg_fill(&d, whole, sizeof(whole));
    drbg_fill(&e, split, 1);
    drbg_fill(&e, split + 1, 31);
    drbg_fill(&e, split + 32, 68);
    CHECK(memcmp(whole, split, sizeof(whole)) == 0,
          "drbg split fill equals whole fill");

    /* Not all zero, no trivial repetition. */
    int nonzero = 0;
    for (int i = 0; i < 96; i++)
        nonzero += out_a[i] != 0;
    CHECK(nonzero > 80, "drbg output not degenerate");

    /* Reseed changes the stream; reseeding with the original
     * seed does not rewind it (ratchet). */
    drbg_t f, g;
    uint8_t out_f[64], out_g[64];
    drbg_seed(&f, SEED_A, sizeof(SEED_A));
    drbg_seed(&g, SEED_A, sizeof(SEED_A));
    drbg_fill(&f, out_f, 32);
    drbg_fill(&g, out_g, 32);
    drbg_reseed(&g, SEED_A, sizeof(SEED_A));
    drbg_fill(&f, out_f + 32, 32);
    drbg_fill(&g, out_g + 32, 32);
    CHECK(memcmp(out_f, out_g, 32) == 0,
          "drbg pre-reseed streams match");
    CHECK(memcmp(out_f + 32, out_g + 32, 32) != 0,
          "drbg reseed changes stream, no rewind");
}

static uint64_t g_words[] = {0, 1, 2, 3, 0xffffffffffffffffULL,
                             7, 8, 9, 10, 11};
static int g_word_idx;
static uint64_t next_word(void *ctx)
{
    (void)ctx;
    return g_words[g_word_idx++ % 10];
}

static void test_below(void)
{
    g_word_idx = 0;
    CHECK(drbg_below(next_word, NULL, 0) == 0, "below(0)=0");
    CHECK(drbg_below(next_word, NULL, 1) == 0, "below(1)=0");
    /* bound 5, mask 7: words 0..3 accepted as-is. */
    CHECK(drbg_below(next_word, NULL, 5) == 0, "below draw 0");
    CHECK(drbg_below(next_word, NULL, 5) == 1, "below draw 1");
    /* word 0xffff.. & 7 = 7 rejected, next word 7 rejected,
     * then 8 & 7 = 0 accepted: rejection, not modulo. */
    g_word_idx = 4;
    CHECK(drbg_below(next_word, NULL, 5) == 0,
          "below rejects out-of-range (no modulo bias)");
    /* Range over many draws from a real DRBG stream. */
    drbg_t d;
    drbg_seed(&d, SEED_A, sizeof(SEED_A));
    int in_range = 1, seen_lo = 0, seen_hi = 0;
    for (int i = 0; i < 10000; i++) {
        uint8_t raw[8];
        drbg_fill(&d, raw, 8);
        uint64_t w;
        memcpy(&w, raw, 8);
        g_words[0] = w;
        g_word_idx = 0;
        uint64_t v = drbg_below(next_word, NULL, 262144);
        if (v >= 262144)
            in_range = 0;
        if (v < 1024)
            seen_lo = 1;
        if (v > 261120)
            seen_hi = 1;
    }
    CHECK(in_range, "below always in range");
    CHECK(seen_lo && seen_hi, "below covers both ends");
}

static void test_entropy_bits(void)
{
    CHECK(aslr_entropy_bits(1) == 0, "bits(1)=0");
    CHECK(aslr_entropy_bits(2) == 1, "bits(2)=1");
    CHECK(aslr_entropy_bits(262144) == 18, "bits(2^18)=18");
    CHECK(aslr_entropy_bits(262143) == 17, "bits(2^18-1)=17");
    CHECK(aslr_entropy_bits(1ULL << 28) == 28, "bits(2^28)=28");
}

int main(void)
{
    test_drbg();
    test_below();
    test_entropy_bits();
    printf("RANDOM-HOST PASS=%d FAIL=%d\n", pass, fail);
    return fail ? 1 : 0;
}
