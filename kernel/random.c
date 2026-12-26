/* Kernel randomness: entropy collection + DRBG (track E).
 * See random.h for the source classes and SECURITY.md for
 * the declared strength in each configuration. */
#include <stddef.h>
#include "random.h"
#include "random_core.h"
#include "kernel.h"
#include "hal.h"
#include "log.h"
#include "pit.h"

cpu_hardening_t cpu_hardening_features(void)
{
    cpu_hardening_t f = {0, 0, 0, 0};
    uint32_t eax, ebx, ecx, edx;
    hal_cpuid(0, 0, &eax, &ebx, &ecx, &edx);
    uint32_t max_leaf = eax;
    if (max_leaf >= 1) {
        hal_cpuid(1, 0, &eax, &ebx, &ecx, &edx);
        f.rdrand = (ecx & (1u << 30)) != 0;
    }
    if (max_leaf >= 7) {
        hal_cpuid(7, 0, &eax, &ebx, &ecx, &edx);
        f.rdseed = (ebx & (1u << 18)) != 0;
        f.smap = (ebx & (1u << 20)) != 0;
        f.smep = (ebx & (1u << 7)) != 0;
    }
    return f;
}

/* RDRAND/RDSEED with bounded retry. CF=1 means success.
 * RDSEED can legitimately fail under contention; the caller
 * falls back to RDRAND, then to jitter, and declares it. */
static int hw_random64(int use_rdseed, uint64_t *out)
{
    int tries = use_rdseed ? 100 : 10;
    for (int i = 0; i < tries; i++) {
        uint64_t v;
        uint8_t ok;
        if (use_rdseed)
            __asm__ volatile("rdseed %0; setc %1"
                             : "=r"(v), "=qm"(ok));
        else
            __asm__ volatile("rdrand %0; setc %1"
                             : "=r"(v), "=qm"(ok));
        if (ok) {
            *out = v;
            return 1;
        }
        hal_pause();
    }
    return 0;
}

static drbg_t g_drbg;
static int g_ready;
static cpu_hardening_t g_feat;
static uint64_t g_bytes_since_reseed;
static uint64_t g_last_reseed_tick;

/* IRQ jitter pool: written from pit_tick_isr (IF=0, BSP),
 * consumed by random_fill under cli. */
static volatile uint64_t g_jitter_pool;
static volatile uint32_t g_jitter_samples;

void random_irq_jitter(uint64_t tsc)
{
    uint64_t p = g_jitter_pool;
    p ^= tsc + 0x9e3779b97f4a7c15ULL + (p << 6) + (p >> 2);
    g_jitter_pool = p;
    if (g_jitter_samples < 0xffffffu)
        g_jitter_samples++;
}

/* TSC jitter measurement: time a fixed dependent loop 512
 * times and hash the deltas. The distinct-count of the low
 * byte is the honest observable; the entropy estimate is
 * capped hard (<=16 bits) because loop timing on an
 * emulator or a quiet machine can be near-deterministic.
 * This material is always mixed in, but it only becomes the
 * declared source when no hardware RNG exists. */
static int jitter_collect(uint8_t pool[32], int *distinct_out)
{
    uint8_t seen[256];
    memset(seen, 0, sizeof(seen));
    sha256_t h;
    sha256_init(&h);
    uint64_t x = hal_rdtsc() | 1;
    int distinct = 0;
    for (int i = 0; i < 512; i++) {
        uint64_t t0 = hal_rdtsc();
        for (int j = 0; j < 64; j++) {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
        }
        uint64_t delta = hal_rdtsc() - t0;
        sha256_update(&h, &delta, sizeof(delta));
        uint8_t low = (uint8_t)delta;
        if (!seen[low]) {
            seen[low] = 1;
            distinct++;
        }
    }
    uint64_t tail = x ^ hal_rdtsc() ^ pit_ticks();
    sha256_update(&h, &tail, sizeof(tail));
    sha256_final(&h, pool);
    *distinct_out = distinct;
    if (distinct >= 128)
        return 16;
    if (distinct >= 32)
        return 8;
    if (distinct >= 8)
        return 4;
    return 1;
}

void random_init(void)
{
    if (g_ready)
        return;
    g_feat = cpu_hardening_features();

    uint8_t material[128];
    uint64_t n = 0;
    const char *source = "weak-jitter";
    int entropy_bits = 0;

    if (g_feat.rdseed || g_feat.rdrand) {
        int use_rdseed = g_feat.rdseed;
        int got = 0;
        for (int i = 0; i < 4; i++) {
            uint64_t v;
            if (hw_random64(use_rdseed, &v)) {
                memcpy(material + n, &v, 8);
                n += 8;
                got++;
            }
        }
        if (got == 4) {
            source = use_rdseed ? "rdseed" : "rdrand";
            entropy_bits = 256;
        } else if (use_rdseed && g_feat.rdrand) {
            /* RDSEED advertised but failing: fall back and
             * say so via the source name. */
            n = 0;
            got = 0;
            for (int i = 0; i < 4; i++) {
                uint64_t v;
                if (hw_random64(0, &v)) {
                    memcpy(material + n, &v, 8);
                    n += 8;
                    got++;
                }
            }
            if (got == 4) {
                source = "rdrand";
                entropy_bits = 256;
            }
        }
    }

    uint8_t jitter[32];
    int distinct = 0;
    int jitter_bits = jitter_collect(jitter, &distinct);
    memcpy(material + n, jitter, 32);
    n += 32;
    uint64_t stamp = hal_rdtsc() ^ (pit_ticks() << 1);
    memcpy(material + n, &stamp, 8);
    n += 8;
    if (entropy_bits == 0)
        entropy_bits = jitter_bits;

    drbg_seed(&g_drbg, material, n);
    drbg_wipe(material, sizeof(material));
    drbg_wipe(jitter, sizeof(jitter));
    g_bytes_since_reseed = 0;
    g_last_reseed_tick = pit_ticks();
    g_ready = 1;
    klog(LOG_INFO, "random",
         "RANDOM source=%s entropy_est_bits=%u jitter_distinct=%u "
         "rdrand=%u rdseed=%u",
         source, (uint64_t)entropy_bits, (uint64_t)distinct,
         (uint64_t)g_feat.rdrand, (uint64_t)g_feat.rdseed);
}

/* Reseed policy: fresh hardware entropy every 1 MiB of
 * output or 60 s of ticks, whichever first; accumulated IRQ
 * jitter mixed in whenever >=64 samples are waiting. Runs
 * with interrupts off (caller), so hardware draws here are
 * bounded-retry and short. */
static void maybe_reseed(void)
{
    if (g_jitter_samples >= 64) {
        uint64_t pool = g_jitter_pool;
        uint32_t samples = g_jitter_samples;
        g_jitter_samples = 0;
        uint8_t buf[16];
        memcpy(buf, &pool, 8);
        memcpy(buf + 8, &samples, 4);
        uint32_t tick = (uint32_t)pit_ticks();
        memcpy(buf + 12, &tick, 4);
        drbg_reseed(&g_drbg, buf, sizeof(buf));
        drbg_wipe(buf, sizeof(buf));
    }
    int due = g_bytes_since_reseed >= (1ULL << 20) ||
              pit_ticks() - g_last_reseed_tick >= 6000;
    if (!due || (!g_feat.rdseed && !g_feat.rdrand))
        return;
    uint8_t fresh[32];
    int got = 0;
    for (int i = 0; i < 4; i++) {
        uint64_t v;
        if (hw_random64(g_feat.rdseed, &v) ||
            (g_feat.rdseed && g_feat.rdrand &&
             hw_random64(0, &v))) {
            memcpy(fresh + got * 8, &v, 8);
            got++;
        }
    }
    if (got == 4)
        drbg_reseed(&g_drbg, fresh, sizeof(fresh));
    drbg_wipe(fresh, sizeof(fresh));
    g_bytes_since_reseed = 0;
    g_last_reseed_tick = pit_ticks();
}

void random_fill(void *buf, uint64_t len)
{
    if (!g_ready)
        random_init();
    uint64_t flags = hal_read_rflags();
    hal_cli();
    maybe_reseed();
    drbg_fill(&g_drbg, buf, len);
    g_bytes_since_reseed += len;
    if (flags & (1ULL << 9))
        hal_sti();
}

uint64_t random_u64(void)
{
    uint64_t v;
    random_fill(&v, sizeof(v));
    return v;
}

static uint64_t below_word(void *ctx)
{
    (void)ctx;
    return random_u64();
}

uint64_t random_below(uint64_t bound)
{
    return drbg_below(below_word, NULL, bound);
}
