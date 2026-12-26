/* Kernel randomness + CPU hardening features (track E).
 *
 * Entropy sources, in order of strength:
 *   1. RDSEED (CPUID leaf 7 EBX bit 18): 256 bits of seed.
 *   2. RDRAND (CPUID leaf 1 ECX bit 30): 256 bits of seed,
 *      conditioned output of the CPU DRBG (in QEMU TCG this
 *      is backed by the host getrandom).
 *   3. TSC jitter loop + PIT/IRQ timing jitter: measured at
 *      boot and declared weak (capped estimate, see
 *      random.c); NOT a CSPRNG claim in that configuration.
 * The DRBG itself is kernel/random_core.h. The boot log line
 * "RANDOM source=... entropy_est_bits=..." states which class
 * is live; SECURITY.md carries the same declaration. */
#ifndef TUSHI_KERNEL_RANDOM_H
#define TUSHI_KERNEL_RANDOM_H

#include <stdint.h>

typedef struct {
    int rdrand;
    int rdseed;
    int smap;
    int smep;
} cpu_hardening_t;

/* CPUID feature probe (no side effects, callable any time). */
cpu_hardening_t cpu_hardening_features(void);

/* Collect entropy, seed the DRBG, log the source class.
 * Called once from kernel_main_high after pit_init; also
 * auto-invoked by random_fill if something asks earlier. */
void random_init(void);

/* Fill buf with DRBG output. Safe from task context on the
 * BSP (state guarded by cli; tasks run only on the BSP,
 * declared in process.c copy path). Reseeds from hardware
 * when available (periodically and from accumulated IRQ
 * jitter). Never blocks, never fails: with a weak seed the
 * output is only as strong as the declared source class. */
void random_fill(void *buf, uint64_t len);

uint64_t random_u64(void);
/* Uniform in [0, bound), masked rejection. bound<=1 -> 0. */
uint64_t random_below(uint64_t bound);

/* Timer-IRQ timing jitter hook (pit_tick_isr, IF=0): cheap
 * rotate-xor of the TSC into a pool that random_fill mixes
 * in once enough samples accumulated. Unquantified entropy:
 * declared, never counted in entropy_est_bits. */
void random_irq_jitter(uint64_t tsc);

#endif /* TUSHI_KERNEL_RANDOM_H */
