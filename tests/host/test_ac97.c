/* Host unit tests for the pure parts of drivers/ac97.h: integer
 * sine generation (period, amplitude, zero crossings ~ frequency),
 * BDL entry encoding, volume register mapping, tone frame counts.
 * drivers/ac97.c itself is kernel-only (port I/O, DMA) and is
 * exercised by booting QEMU with `-device AC97` and checking the
 * captured wav; it is not linked here.
 *
 * Standalone main: gcc -std=c11 -Wall -Wextra -Werror
 *   -fsanitize=address,undefined -Idrivers
 *   tests/host/test_ac97.c -o /tmp/test_ac97 && /tmp/test_ac97 */
#include <stdio.h>
#include <stddef.h>
#include "ac97.h"

static int passed, failed;
#define CHECK(name, cond) do { \
    if (cond) { passed++; printf("PASS %s\n", name); } \
    else { failed++; printf("FAIL %s (line %d)\n", name, __LINE__); } \
} while (0)

/* Count sign changes over `n` samples, ignoring exact zeros (a
 * sample landing on zero is neither crossing nor non-crossing). */
static int zero_crossings(uint32_t freq, uint32_t rate, uint32_t n)
{
    int crossings = 0;
    int prev_sign = 0;
    for (uint32_t i = 0; i < n; i++) {
        int16_t s = ac97_sine_sample(i, freq, rate);
        int sign = (s > 0) - (s < 0);
        if (sign != 0) {
            if (prev_sign != 0 && sign != prev_sign)
                crossings++;
            prev_sign = sign;
        }
    }
    return crossings;
}

static void test_sine_basics(void)
{
    CHECK("sine starts at zero",
          ac97_sine_sample(0, 440, AC97_SAMPLE_RATE) == 0);
    CHECK("sine freq zero is silence",
          ac97_sine_sample(100, 0, AC97_SAMPLE_RATE) == 0);
    CHECK("sine rate zero is silence", ac97_sine_sample(100, 440, 0) == 0);
    CHECK("sine at nyquist is silence",
          ac97_sine_sample(1, AC97_SAMPLE_RATE / 2, AC97_SAMPLE_RATE) == 0);
    CHECK("sine above nyquist is silence",
          ac97_sine_sample(1, 30000, AC97_SAMPLE_RATE) == 0);

    /* 1000 Hz at 48 kHz: period exactly 48 samples, peak at 12. */
    CHECK("sine 1k peak at quarter period",
          ac97_sine_sample(12, 1000, AC97_SAMPLE_RATE)
              == AC97_TONE_AMPLITUDE);
    CHECK("sine 1k trough at three-quarter period",
          ac97_sine_sample(36, 1000, AC97_SAMPLE_RATE)
              == -AC97_TONE_AMPLITUDE);
    CHECK("sine 1k zero at half period",
          ac97_sine_sample(24, 1000, AC97_SAMPLE_RATE) == 0);

    int period_exact = 1;
    int half_wave_antisym = 1;
    for (uint32_t i = 0; i < 4800; i++) {
        if (ac97_sine_sample(i, 1000, AC97_SAMPLE_RATE)
            != ac97_sine_sample(i + 48, 1000, AC97_SAMPLE_RATE))
            period_exact = 0;
        if (ac97_sine_sample(i, 1000, AC97_SAMPLE_RATE)
            != -ac97_sine_sample(i + 24, 1000, AC97_SAMPLE_RATE))
            half_wave_antisym = 0;
    }
    CHECK("sine 1k exact period 48", period_exact);
    CHECK("sine 1k half-wave antisymmetry", half_wave_antisym);

    /* 480 Hz: period exactly 100 samples. */
    int period_480 = 1;
    for (uint32_t i = 0; i < 4800; i++)
        if (ac97_sine_sample(i, 480, AC97_SAMPLE_RATE)
            != ac97_sine_sample(i + 100, 480, AC97_SAMPLE_RATE))
            period_480 = 0;
    CHECK("sine 480 exact period 100", period_480);
}

static void test_sine_amplitude_and_frequency(void)
{
    /* One second of 440 Hz: peak, RMS, and zero crossings. */
    int32_t peak = 0, trough = 0;
    int64_t sum_sq = 0;
    for (uint32_t i = 0; i < AC97_SAMPLE_RATE; i++) {
        int32_t s = ac97_sine_sample(i, 440, AC97_SAMPLE_RATE);
        if (s > peak)
            peak = s;
        if (s < trough)
            trough = s;
        sum_sq += (int64_t)s * s;
    }
    CHECK("sine 440 peak near amplitude",
          peak <= AC97_TONE_AMPLITUDE && peak >= AC97_TONE_AMPLITUDE - 200);
    CHECK("sine 440 trough near -amplitude",
          trough >= -AC97_TONE_AMPLITUDE
          && trough <= -AC97_TONE_AMPLITUDE + 200);
    /* RMS of a sine is amplitude/sqrt(2) ~ 9899; allow 2%. Compare
     * squared to stay integer: mean square vs amplitude^2/2. */
    int64_t mean_sq = sum_sq / AC97_SAMPLE_RATE;
    int64_t want_sq = (int64_t)AC97_TONE_AMPLITUDE * AC97_TONE_AMPLITUDE / 2;
    int64_t diff = mean_sq > want_sq ? mean_sq - want_sq : want_sq - mean_sq;
    CHECK("sine 440 rms within 2 percent", diff * 50 <= want_sq);

    int zc440 = zero_crossings(440, AC97_SAMPLE_RATE, AC97_SAMPLE_RATE);
    CHECK("sine 440 zero crossings ~880/s", zc440 >= 878 && zc440 <= 882);
    int zc1000 = zero_crossings(1000, AC97_SAMPLE_RATE, AC97_SAMPLE_RATE);
    CHECK("sine 1k zero crossings ~2000/s", zc1000 >= 1998 && zc1000 <= 2002);
    /* Non-divisor frequency: phase must not drift. */
    int zc1234 = zero_crossings(1234, AC97_SAMPLE_RATE, AC97_SAMPLE_RATE);
    CHECK("sine 1234 zero crossings ~2468/s",
          zc1234 >= 2466 && zc1234 <= 2470);
    int zc20 = zero_crossings(20, AC97_SAMPLE_RATE, AC97_SAMPLE_RATE);
    CHECK("sine 20 zero crossings ~40/s", zc20 >= 38 && zc20 <= 42);
    int zc20k = zero_crossings(20000, AC97_SAMPLE_RATE, AC97_SAMPLE_RATE);
    CHECK("sine 20k zero crossings ~40000/s",
          zc20k >= 39990 && zc20k <= 40010);

    /* Long-run phase exactness: sample far in the future equals the
     * same phase computed from the reduced index (440 Hz, 1 s is an
     * exact number of periods). */
    CHECK("sine phase exact after 1000 s",
          ac97_sine_sample(1000u * AC97_SAMPLE_RATE + 27u, 440,
                           AC97_SAMPLE_RATE)
              == ac97_sine_sample(27, 440, AC97_SAMPLE_RATE));
}

static void test_bdl_encode(void)
{
    ac97_bdl_entry_t e = ac97_bdl_encode(0x00100000u, 32768, 0, 0);
    CHECK("bdl plain addr", e.addr == 0x00100000u);
    CHECK("bdl plain control is word count", e.control == 32768u);

    e = ac97_bdl_encode(0x00100001u, 960, 1, 0);
    CHECK("bdl addr bit0 masked", e.addr == 0x00100000u);
    CHECK("bdl ioc set, bup clear",
          e.control == (AC97_BDL_IOC | 960u));

    e = ac97_bdl_encode(0xDEADBE00u, 0xFFFFu, 1, 1);
    CHECK("bdl ioc+bup+max length",
          e.control == (AC97_BDL_IOC | AC97_BDL_BUP | 0xFFFFu)
          && e.addr == 0xDEADBE00u);

    e = ac97_bdl_encode(0, 0, 0, 1);
    CHECK("bdl bup only", e.control == AC97_BDL_BUP && e.addr == 0);

    CHECK("bdl entry size 8", sizeof(ac97_bdl_entry_t) == 8);
    CHECK("bdl entry offsets",
          offsetof(ac97_bdl_entry_t, addr) == 0
          && offsetof(ac97_bdl_entry_t, control) == 4);
}

static void test_volume_regs(void)
{
    CHECK("volume 100 master 0 dB", ac97_master_volume_reg(100) == 0x0000);
    CHECK("volume 100 pcm 0 dB", ac97_pcm_volume_reg(100) == 0x0000);
    CHECK("volume default 85 unmuted 0 dB",
          ac97_master_volume_reg(AC97_DEFAULT_VOLUME) == 0x0000
          && ac97_pcm_volume_reg(AC97_DEFAULT_VOLUME) == 0x0000);
    CHECK("volume 0 master muted", ac97_master_volume_reg(0) == 0x8000);
    CHECK("volume 0 pcm muted", ac97_pcm_volume_reg(0) == 0x8000);
    CHECK("volume above 100 clamps",
          ac97_master_volume_reg(255) == 0x0000
          && ac97_pcm_volume_reg(255) == 0x0000);
    /* 50%: 4 attenuation steps each side, both channels equal. */
    CHECK("volume 50 master att 4/4", ac97_master_volume_reg(50) == 0x0404);
    CHECK("volume 50 pcm att 4/4", ac97_pcm_volume_reg(50) == 0x0404);
    CHECK("volume 25 att 9/9",
          ac97_master_volume_reg(25) == 0x0909
          && ac97_pcm_volume_reg(25) == 0x0909);

    int monotonic = 1;
    int unmuted = 1;
    for (int p = 1; p < 100; p++) {
        if (ac97_volume_attenuation((uint8_t)p)
            < ac97_volume_attenuation((uint8_t)(p + 1)))
            monotonic = 0;
        if ((ac97_master_volume_reg((uint8_t)p) & 0x8000u)
            || (ac97_pcm_volume_reg((uint8_t)p) & 0x8000u))
            unmuted = 0;
    }
    CHECK("volume attenuation monotonic in percent", monotonic);
    CHECK("volume 1..99 never muted", unmuted);
    /* Attenuation fields stay inside their register widths. */
    CHECK("volume 1 fields in range",
          (ac97_master_volume_reg(1) & ~0x3F3Fu) == 0
          && (ac97_pcm_volume_reg(1) & ~0x1F1Fu) == 0);
}

static void test_tone_frames(void)
{
    CHECK("frames 1000 ms at 48k", ac97_tone_frames(1000, 48000) == 48000);
    CHECK("frames 500 ms at 48k", ac97_tone_frames(500, 48000) == 24000);
    CHECK("frames 10 ms at 48k", ac97_tone_frames(10, 48000) == 480);
    CHECK("frames max tone fits 32 entries of 16384",
          ac97_tone_frames(AC97_TONE_MAX_MS, AC97_SAMPLE_RATE)
              <= 32u * 16384u);
    CHECK("frames zero duration", ac97_tone_frames(0, 48000) == 0);
}

int main(void)
{
    test_sine_basics();
    test_sine_amplitude_and_frequency();
    test_bdl_encode();
    test_volume_regs();
    test_tone_frames();
    printf("%d PASS / %d FAIL / 0 SKIP\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
