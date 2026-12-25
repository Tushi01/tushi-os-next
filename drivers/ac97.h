/* AC'97 audio driver (M9): Intel ICH / 82801AA bus-master controller
 * (PCI 8086:2415, QEMU `-device AC97`) with its codec, PCM-out only.
 *
 * Scope, deliberately narrow: one synchronous sine-tone playback path
 * at the AC'97 native format, 48 kHz 16-bit stereo. No capture, no
 * surround/SPDIF, no streaming ring, no IRQ (polling with bounded
 * waits everywhere; the PCI INTx line is disabled by
 * pci_enable_bus_master). Absent or wedged hardware degrades to a
 * negative return code, never a hang or panic.
 *
 * The pure helpers below (sine generation, BDL entry encoding, volume
 * register mapping) are header-only and host-testable
 * (tests/host/test_ac97.c); drivers/ac97.c is the kernel half. */
#ifndef TUSHI_DRIVERS_AC97_H
#define TUSHI_DRIVERS_AC97_H

#include <stdint.h>

#define AC97_VENDOR_ID       0x8086u
#define AC97_DEVICE_ID_ICH   0x2415u /* 82801AA, QEMU AC97 */
#define AC97_SAMPLE_RATE     48000u  /* Hz, AC'97 native / VRA target */
#define AC97_CHANNELS        2u      /* stereo, L then R per frame */
/* Peak sine amplitude in int16 units (~-7.4 dBFS). With the default
 * volume (85%, ~0 dB total attenuation) the output peaks around
 * 0.43 of full scale: clearly audible, no clipping headroom issue. */
#define AC97_TONE_AMPLITUDE  14000
#define AC97_DEFAULT_VOLUME  85u     /* percent, applied by ac97_init */
#define AC97_TONE_MIN_FREQ   20u     /* Hz */
#define AC97_TONE_MAX_FREQ   20000u  /* Hz, below 24 kHz Nyquist */
#define AC97_TONE_MIN_MS     10u
/* 10 s at 48 kHz stereo = 480000 frames; chunked at 16384 frames per
 * BDL entry that is 30 entries, inside the 32-entry architectural
 * BDL. The DMA buffer is ~1.9 MiB of contiguous frames. */
#define AC97_TONE_MAX_MS     10000u

/* Negative return codes shared by the API below. */
#define AC97_ERR_NODEV   (-1) /* no AC'97 controller found / not init */
#define AC97_ERR_IO      (-2) /* device present but not responding */
#define AC97_ERR_INVAL   (-3) /* argument out of range */
#define AC97_ERR_TIMEOUT (-4) /* bounded wait expired */
#define AC97_ERR_NOMEM   (-5) /* DMA allocation failed / above 4 GiB */
#define AC97_ERR_BUSY    (-6) /* a tone is already playing */

/* One Buffer Descriptor List entry, as the controller reads it from
 * DMA memory: physical buffer address (bit 0 reserved, must be 0)
 * and a control dword: bits 15:0 length in 16-bit samples (words;
 * one stereo frame is 2), bit 30 BUP, bit 31 IOC. Bits 29:16 are
 * reserved and written as 0. */
typedef struct {
    uint32_t addr;
    uint32_t control;
} ac97_bdl_entry_t;

#define AC97_BDL_BUP (1u << 30) /* underrun: repeat last sample */
#define AC97_BDL_IOC (1u << 31) /* set BCIS in status on completion */

/* Pure BDL entry encode. `samples` is the buffer length in 16-bit
 * words (L+R interleaved), 1..65535 for a real buffer; 0 encodes a
 * no-op entry. The address bit 0 is masked off (reserved). */
static inline ac97_bdl_entry_t ac97_bdl_encode(uint32_t addr,
                                               uint16_t samples,
                                               int ioc, int bup)
{
    ac97_bdl_entry_t e;
    e.addr = addr & ~1u;
    e.control = (uint32_t)samples
              | (ioc ? AC97_BDL_IOC : 0u)
              | (bup ? AC97_BDL_BUP : 0u);
    return e;
}

/* Quarter-wave sine table: sin(i/64 * pi/2) * 32767, i = 0..64.
 * Integer-only synthesis (no float/libm in the kernel): the phase is
 * computed exactly as (index * freq) mod rate, mapped into the first
 * quadrant by symmetry, then linearly interpolated between table
 * entries at 1/4-entry resolution. Worst-case error vs a true sine
 * is well under 1% of full scale (host-tested via RMS/peak). */
static const int16_t ac97_sine_quarter[65] = {
    0, 804, 1608, 2410, 3212, 4011, 4808, 5602,
    6393, 7179, 7962, 8739, 9512, 10278, 11039, 11793,
    12539, 13279, 14010, 14732, 15446, 16151, 16846, 17530,
    18204, 18868, 19519, 20159, 20787, 21403, 22005, 22594,
    23170, 23731, 24279, 24811, 25329, 25832, 26319, 26790,
    27245, 27683, 28105, 28510, 28898, 29268, 29621, 29956,
    30273, 30571, 30852, 31113, 31356, 31580, 31785, 31971,
    32137, 32285, 32412, 32521, 32609, 32678, 32728, 32757,
    32767,
};

/* Pure sine sample: the `index`-th sample (0-based, one channel) of
 * a sine at `freq_hz` sampled at `sample_rate` Hz, peak amplitude
 * AC97_TONE_AMPLITUDE. Returns 0 for freq 0, rate 0, or freq at or
 * above Nyquist (declared, not aliased). Phase is exact for any
 * index: (index * freq) mod rate never accumulates drift, so the
 * long-run frequency is exact even when rate/freq is not integral. */
static inline int16_t ac97_sine_sample(uint32_t index, uint32_t freq_hz,
                                       uint32_t sample_rate)
{
    if (freq_hz == 0 || sample_rate == 0 || freq_hz >= sample_rate / 2u)
        return 0;
    /* Phase within one period, as a 32-bit fraction of a turn. */
    uint64_t rem = ((uint64_t)index * freq_hz) % sample_rate;
    uint32_t phase = (uint32_t)((rem << 32) / sample_rate);
    uint32_t quadrant = phase >> 30;
    uint32_t within = phase & 0x3FFFFFFFu; /* position in quadrant */
    if (quadrant & 1u)
        within = 0x40000000u - within; /* mirror odd quadrants */
    /* Table position at 1/4-entry resolution: x in [0, 256]. */
    uint32_t x = within >> 22;
    uint32_t idx = x >> 2;        /* 0..64 */
    uint32_t frac = x & 3u;
    int32_t v;
    if (idx >= 64u) {
        v = ac97_sine_quarter[64];
    } else {
        int32_t a = ac97_sine_quarter[idx];
        int32_t b = ac97_sine_quarter[idx + 1u];
        v = a + (b - a) * (int32_t)frac / 4;
    }
    if (quadrant >= 2u)
        v = -v;
    return (int16_t)(v * AC97_TONE_AMPLITUDE / 32767);
}

/* Frames (stereo sample pairs) in `duration_ms` at `sample_rate`.
 * Pure; truncates toward zero. */
static inline uint32_t ac97_tone_frames(uint32_t duration_ms,
                                        uint32_t sample_rate)
{
    return (uint32_t)(((uint64_t)duration_ms * sample_rate) / 1000u);
}

/* Volume register mapping, pure. Both codec volume registers use
 * 1.5 dB attenuation steps (0 = loudest) plus a mute bit; the
 * attenuation is split evenly between master and PCM-out so the
 * total follows a roughly quadratic (perceptual) percent curve:
 * att_each = (100-p)^2 / 624 steps, i.e. 50% -> 4+4 steps = -12 dB,
 * 25% -> 9+9 = -27 dB, 10% -> 13+13 = -39 dB, >=76% -> 0 dB.
 * percent 0 mutes; percent above 100 clamps to 100. */
static inline uint32_t ac97_volume_attenuation(uint8_t percent)
{
    if (percent >= 100u)
        return 0;
    uint32_t d = 100u - percent;
    return (d * d) / 624u;
}

/* Master volume register (NAM 0x02): bit 15 mute, bits 13:8 left
 * attenuation (6 bit), bits 5:0 right. */
static inline uint16_t ac97_master_volume_reg(uint8_t percent)
{
    if (percent == 0)
        return 0x8000u;
    uint32_t att = ac97_volume_attenuation(percent);
    if (att > 63u)
        att = 63u;
    return (uint16_t)((att << 8) | att);
}

/* PCM-out volume register (NAM 0x18): bit 15 mute, bits 12:8 left
 * attenuation (5 bit), bits 4:0 right. */
static inline uint16_t ac97_pcm_volume_reg(uint8_t percent)
{
    if (percent == 0)
        return 0x8000u;
    uint32_t att = ac97_volume_attenuation(percent);
    if (att > 31u)
        att = 31u;
    return (uint16_t)((att << 8) | att);
}

/* Find the controller (8086:2415 preferred, else any Intel class
 * 04/01 multimedia-audio function with the same ICH register model),
 * enable I/O + bus mastering, cold-reset the AC-link, wait (bounded)
 * for codec ready, reset the codec, power up the DAC, set 48 kHz
 * (VRA enabled only if the codec advertises it in Extended Audio ID
 * and the rate readback confirms 48000; otherwise VRA is left off
 * and the codec runs at its fixed native 48 kHz), unmute master and
 * PCM-out at AC97_DEFAULT_VOLUME.
 * Returns 0 on success, AC97_ERR_NODEV when no controller exists
 * (degraded, boot continues), AC97_ERR_IO when one exists but the
 * codec does not answer. Idempotent: a second call after success
 * returns 0 without touching hardware. Call from task context. */
int ac97_init(void);

/* 1 after a successful ac97_init, 0 otherwise. */
int ac97_present(void);

/* Set master + PCM-out volume, percent 0 (mute) .. 100 (clamped).
 * Returns 0, or AC97_ERR_NODEV before a successful init. */
int ac97_set_volume(uint8_t percent);

/* Play a sine tone synchronously: generate stereo 16-bit PCM at
 * 48 kHz, DMA it through the PCM-out BDL, poll (bounded) for
 * completion, stop the channel, free the buffers. A 2 ms linear
 * fade in/out avoids clicks. freq must be 20..20000 Hz and duration
 * 10..10000 ms. Blocks for roughly the tone duration; call from
 * task context, not IRQ. Returns 0 or a negative AC97_ERR_*. */
int ac97_play_tone(uint32_t freq_hz, uint32_t duration_ms);

#endif /* TUSHI_DRIVERS_AC97_H */
