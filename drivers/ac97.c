/* AC'97 PCM-out driver (M9). See ac97.h for scope and API.
 *
 * Register model: Intel ICH (82801AA, PCI 8086:2415; QEMU's AC97
 * device). BAR0 = NAM (Native Audio Mixer, codec registers, 16-bit
 * I/O), BAR1 = NABM (Native Audio Bus Master, DMA engines + global
 * control/status). Only the PCM-out engine (NABM + 0x10) is used.
 *
 * Everything polls with a bound: a PIT-tick deadline when the tick
 * is running, plus an iteration cap so a frozen tick (interrupts
 * off) or a wedged device still cannot hang the kernel. No IRQ is
 * used; descriptor IOC is set on the last buffer only so completion
 * is visible in the status register (BCIS), IOCE stays off.
 *
 * Declared limits: the codec-access semaphore (NABM + 0x34) is not
 * taken (single driver, no competing mixer access; QEMU ignores
 * it), DMA buffers must land below 4 GiB (32-bit BDBAR/descriptor
 * addresses), and playback is synchronous from task context. */
#include "ac97.h"
#include "hal.h"
#include "pci.h"
#include "kernel.h" /* frames_alloc_contiguous, phys_ptr, frame_free */
#include "log.h"
#include "pit.h"

/* NAM (codec mixer) registers, 16-bit. */
#define NAM_RESET        0x00u
#define NAM_MASTER_VOL   0x02u
#define NAM_PCM_OUT_VOL  0x18u
#define NAM_POWERDOWN    0x26u
#define NAM_EXT_AUDIO_ID 0x28u /* bit 0: VRA supported */
#define NAM_EXT_AUDIO_ST 0x2Au /* bit 0: VRA enable */
#define NAM_PCM_DAC_RATE 0x2Cu
#define NAM_EXT_VRA      0x0001u
#define NAM_PD_MASK      0x000Fu /* ADC/DAC/Vref powerdown bits */

/* NABM PCM-out engine (base + 0x10). */
#define NABM_PO_BDBAR 0x10u /* u32: BDL physical base */
#define NABM_PO_CIV   0x14u /* u8: current index (RO) */
#define NABM_PO_LVI   0x15u /* u8: last valid index */
#define NABM_PO_SR    0x16u /* u16: status */
#define NABM_PO_PICB  0x18u /* u16: samples left in current buffer */
#define NABM_PO_PIV   0x1Au /* u8: prefetched index (RO, unused) */
#define NABM_PO_CR    0x1Bu /* u8: control */
#define NABM_GLOB_CNT 0x2Cu /* u32 */
#define NABM_GLOB_STA 0x30u /* u32 */

/* PCM-out status bits. LVBCI/BCIS/FIFOE are write-1-to-clear. */
#define PO_SR_DCH   0x0001u /* DMA controller halted */
#define PO_SR_CELV  0x0002u /* current index == last valid */
#define PO_SR_LVBCI 0x0004u /* last valid buffer completion */
#define PO_SR_BCIS  0x0008u /* buffer completion (IOC descriptor) */
#define PO_SR_FIFOE 0x0010u /* FIFO error */
#define PO_SR_CLEAR (PO_SR_LVBCI | PO_SR_BCIS | PO_SR_FIFOE)

/* PCM-out control bits. */
#define PO_CR_RPBM 0x01u /* run / pause bus master */
#define PO_CR_RR   0x02u /* reset engine registers (self-clearing) */
/* LVBIE/FEIE/IOCE (0x04/0x08/0x10) stay 0: polling, no IRQ. */

/* Global control/status. Cold reset: writing 0 asserts the AC-link
 * reset, writing bit 1 deasserts it (the power-on value of the
 * register has bit 1 set); bit 3 (shut off) must stay 0. GIE
 * (bit 0) stays 0. Primary codec ready is GLOB_STA bit 18. */
#define GLOB_CNT_COLD_RESET 0x00000002u
#define GLOB_STA_PCR        0x00040000u

#define PAGE_BYTES     4096u
#define CHUNK_FRAMES   16384u /* per BDL entry: 32768 words, ~341 ms */
#define MAX_BDL_ENTRIES 32u
#define FADE_FRAMES    96u    /* 2 ms at 48 kHz */

static uint16_t g_nam;      /* BAR0 I/O base, 0 = none */
static uint16_t g_nabm;     /* BAR1 I/O base */
static int g_present;
static int g_vra;           /* VRA enabled and rate confirmed */
static int g_playing;       /* synchronous-playback guard */

static uint16_t nam_read(uint16_t reg)
{
    return hal_inw((uint16_t)(g_nam + reg));
}

static void nam_write(uint16_t reg, uint16_t value)
{
    hal_outw((uint16_t)(g_nam + reg), value);
}

/* Bounded wait: PIT deadline (when the tick runs) AND an iteration
 * cap. wait_expired() also paces the poll loop with pauses so the
 * iteration cap corresponds to far more wall time than the nominal
 * timeout even if ticks are frozen. */
typedef struct {
    uint64_t tick_deadline;
    int use_ticks;
    uint32_t polls_left;
} wait_t;

static void wait_init(wait_t *w, uint32_t timeout_ms, uint32_t polls_per_ms)
{
    uint32_t hz = pit_hz();
    w->use_ticks = hz > 0;
    w->tick_deadline = pit_ticks()
                     + (uint64_t)timeout_ms * hz / 1000u + 1u;
    w->polls_left = timeout_ms * polls_per_ms + 1000u;
}

static int wait_expired(wait_t *w)
{
    if (w->polls_left == 0)
        return 1;
    w->polls_left--;
    if (w->use_ticks && pit_ticks() >= w->tick_deadline)
        return 1;
    for (int i = 0; i < 20; i++)
        hal_pause();
    return 0;
}

static void io_barrier(void)
{
    __asm__ volatile("mfence" ::: "memory");
}

/* Stop the PCM-out engine and clear its latched status bits.
 * Bounded; a device that never reports halted is logged, not waited
 * on forever. */
static int po_stop(void)
{
    hal_outb((uint16_t)(g_nabm + NABM_PO_CR), 0);
    wait_t w;
    wait_init(&w, 200, 2000);
    while (!(hal_inw((uint16_t)(g_nabm + NABM_PO_SR)) & PO_SR_DCH)) {
        if (wait_expired(&w)) {
            klog(LOG_WARN, "ac97", "PCM out did not halt (SR=%x)",
                 (uint64_t)hal_inw((uint16_t)(g_nabm + NABM_PO_SR)));
            return -1; /* DMA may still be live: caller must not free */
        }
    }
    hal_outw((uint16_t)(g_nabm + NABM_PO_SR), (uint16_t)PO_SR_CLEAR);
    return 0;
}

/* Reset the PCM-out engine registers (CIV/LVI/PICB to 0). The RR bit
 * is self-clearing; bounded wait, warn-only on timeout. */
static void po_reset_regs(void)
{
    hal_outb((uint16_t)(g_nabm + NABM_PO_CR), (uint8_t)PO_CR_RR);
    wait_t w;
    wait_init(&w, 200, 2000);
    while (hal_inb((uint16_t)(g_nabm + NABM_PO_CR)) & PO_CR_RR) {
        if (wait_expired(&w)) {
            klog(LOG_WARN, "ac97", "PCM out register reset stuck");
            break;
        }
    }
    hal_outb((uint16_t)(g_nabm + NABM_PO_CR), 0);
    hal_outw((uint16_t)(g_nabm + NABM_PO_SR), (uint16_t)PO_SR_CLEAR);
}

int ac97_present(void)
{
    return g_present;
}

int ac97_set_volume(uint8_t percent)
{
    if (!g_present)
        return AC97_ERR_NODEV;
    if (percent > 100u)
        percent = 100u;
    nam_write(NAM_MASTER_VOL, ac97_master_volume_reg(percent));
    nam_write(NAM_PCM_OUT_VOL, ac97_pcm_volume_reg(percent));
    return 0;
}

int ac97_init(void)
{
    if (g_present)
        return 0;

    pci_device_t devs[32];
    int n = pci_scan(devs, 32);
    const pci_device_t *found = NULL;
    const pci_device_t *fallback = NULL;
    for (int i = 0; i < n; i++) {
        if (devs[i].vendor != AC97_VENDOR_ID)
            continue;
        if (devs[i].device == AC97_DEVICE_ID_ICH) {
            found = &devs[i];
            break;
        }
        /* Other Intel ICH AC'97 functions share this register model. */
        if (devs[i].class_code == 0x04u && devs[i].subclass == 0x01u
            && fallback == NULL)
            fallback = &devs[i];
    }
    if (found == NULL)
        found = fallback;
    if (found == NULL) {
        klog(LOG_INFO, "ac97", "no AC97 controller found, audio off");
        return AC97_ERR_NODEV;
    }

    pci_bar_t nam_bar, nabm_bar;
    if (pci_bar_decode(found->bar[0], found->bar[1], &nam_bar) != 0
        || pci_bar_decode(found->bar[1], found->bar[2], &nabm_bar) != 0
        || !nam_bar.is_io || !nabm_bar.is_io
        || nam_bar.addr == 0 || nabm_bar.addr == 0
        || nam_bar.addr > 0xFFFFu || nabm_bar.addr > 0xFFFFu) {
        klog(LOG_WARN, "ac97", "controller %x:%x has unusable BARs",
             (uint64_t)found->vendor, (uint64_t)found->device);
        return AC97_ERR_IO;
    }
    g_nam = (uint16_t)nam_bar.addr;
    g_nabm = (uint16_t)nabm_bar.addr;
    pci_enable_bus_master(found); /* I/O space + DMA + INTx disabled */

    /* Cold-reset the AC-link, then wait for the primary codec. */
    hal_outb((uint16_t)(g_nabm + NABM_PO_CR), 0);
    hal_outl((uint16_t)(g_nabm + NABM_GLOB_CNT), 0);
    wait_t settle;
    wait_init(&settle, 10, 2000);
    while (!wait_expired(&settle)) {
        /* brief reset assertion; loop exits on its bound */
    }
    hal_outl((uint16_t)(g_nabm + NABM_GLOB_CNT), GLOB_CNT_COLD_RESET);

    wait_t w;
    wait_init(&w, 1000, 2000);
    int codec_ready = 0;
    for (;;) {
        if (hal_inl((uint16_t)(g_nabm + NABM_GLOB_STA)) & GLOB_STA_PCR) {
            codec_ready = 1;
            break;
        }
        if (wait_expired(&w))
            break;
    }

    /* Codec register reset (any write), then probe: a floating bus
     * reads back 0xFFFF and means no codec answered. */
    nam_write(NAM_RESET, 0);
    uint16_t ext_id = nam_read(NAM_EXT_AUDIO_ID);
    if (ext_id == 0xFFFFu) {
        klog(LOG_WARN, "ac97",
             "codec did not answer (NAM=%x NABM=%x PCR=%d)",
             (uint64_t)g_nam, (uint64_t)g_nabm, (int64_t)codec_ready);
        g_nam = 0;
        g_nabm = 0;
        return AC97_ERR_IO;
    }
    if (!codec_ready)
        klog(LOG_WARN, "ac97",
             "codec-ready bit never set, mixer answers anyway");

    /* Power up DAC/ADC/Vref (clear powerdown bits, keep the rest). */
    nam_write(NAM_POWERDOWN,
              (uint16_t)(nam_read(NAM_POWERDOWN) & ~NAM_PD_MASK));

    /* 48 kHz: enable VRA only when advertised, and only keep it if
     * the DAC rate readback confirms 48000; otherwise fall back to
     * the codec's fixed native 48 kHz with VRA off. */
    g_vra = 0;
    uint16_t rate_readback = 0;
    if (ext_id & NAM_EXT_VRA) {
        nam_write(NAM_EXT_AUDIO_ST,
                  (uint16_t)(nam_read(NAM_EXT_AUDIO_ST) | NAM_EXT_VRA));
        nam_write(NAM_PCM_DAC_RATE, (uint16_t)AC97_SAMPLE_RATE);
        rate_readback = nam_read(NAM_PCM_DAC_RATE);
        if (rate_readback == AC97_SAMPLE_RATE) {
            g_vra = 1;
        } else {
            nam_write(NAM_EXT_AUDIO_ST,
                      (uint16_t)(nam_read(NAM_EXT_AUDIO_ST)
                                 & ~NAM_EXT_VRA));
            klog(LOG_WARN, "ac97",
                 "VRA rate readback %u != 48000, fixed rate instead",
                 (uint64_t)rate_readback);
        }
    }

    (void)po_stop();
    po_reset_regs();

    g_present = 1;
    ac97_set_volume(AC97_DEFAULT_VOLUME); /* unmute master + PCM out */
    klog(LOG_INFO, "ac97",
         "ICH AC97 at NAM=%x NABM=%x, 48000 Hz 16-bit stereo, VRA %s, "
         "volume %u%%",
         (uint64_t)g_nam, (uint64_t)g_nabm,
         g_vra ? "on (rate confirmed)" : "off (fixed native rate)",
         (uint64_t)AC97_DEFAULT_VOLUME);
    return 0;
}

static void free_pages(uint64_t pa, uint32_t pages)
{
    for (uint32_t i = 0; i < pages; i++)
        frame_free(pa + (uint64_t)i * PAGE_BYTES);
}

int ac97_play_tone(uint32_t freq_hz, uint32_t duration_ms)
{
    if (!g_present)
        return AC97_ERR_NODEV;
    if (freq_hz < AC97_TONE_MIN_FREQ || freq_hz > AC97_TONE_MAX_FREQ
        || duration_ms < AC97_TONE_MIN_MS
        || duration_ms > AC97_TONE_MAX_MS)
        return AC97_ERR_INVAL;
    if (g_playing)
        return AC97_ERR_BUSY;

    uint32_t frames = ac97_tone_frames(duration_ms, AC97_SAMPLE_RATE);
    uint32_t entries = (frames + CHUNK_FRAMES - 1u) / CHUNK_FRAMES;
    if (entries == 0 || entries > MAX_BDL_ENTRIES)
        return AC97_ERR_INVAL; /* unreachable given the caps above */
    uint64_t bytes = (uint64_t)frames * AC97_CHANNELS * 2u;
    uint32_t pcm_pages = (uint32_t)((bytes + PAGE_BYTES - 1u) / PAGE_BYTES);

    g_playing = 1;
    uint64_t pcm_pa = frames_alloc_contiguous(pcm_pages);
    uint64_t bdl_pa = frames_alloc_contiguous(1);
    if (pcm_pa == 0 || bdl_pa == 0
        || pcm_pa + bytes > 0x100000000ull || bdl_pa >= 0x100000000ull) {
        if (pcm_pa != 0)
            free_pages(pcm_pa, pcm_pages);
        if (bdl_pa != 0)
            free_pages(bdl_pa, 1);
        g_playing = 0;
        klog(LOG_WARN, "ac97", "tone DMA allocation failed (%u pages)",
             (uint64_t)pcm_pages);
        return AC97_ERR_NOMEM;
    }

    /* Interleaved stereo PCM with a short fade in/out (no clicks;
     * also ends near zero so the underrun policy never holds a DC
     * sample). */
    int16_t *pcm = (int16_t *)phys_ptr(pcm_pa);
    for (uint32_t i = 0; i < frames; i++) {
        int32_t s = ac97_sine_sample(i, freq_hz, AC97_SAMPLE_RATE);
        uint32_t edge = i < frames - 1u - i ? i : frames - 1u - i;
        if (edge < FADE_FRAMES)
            s = s * (int32_t)edge / (int32_t)FADE_FRAMES;
        pcm[2u * i] = (int16_t)s;
        pcm[2u * i + 1u] = (int16_t)s;
    }

    /* BDL: chunked entries; IOC on the last so completion latches
     * BCIS, BUP=0 everywhere so underrun emits zeros, not a held
     * last sample. Remaining entries are already zeroed. */
    ac97_bdl_entry_t *bdl = (ac97_bdl_entry_t *)phys_ptr(bdl_pa);
    uint32_t done_frames = 0;
    for (uint32_t e = 0; e < entries; e++) {
        uint32_t chunk = frames - done_frames;
        if (chunk > CHUNK_FRAMES)
            chunk = CHUNK_FRAMES;
        int last = e == entries - 1u;
        bdl[e] = ac97_bdl_encode(
            (uint32_t)(pcm_pa + (uint64_t)done_frames * 4u),
            (uint16_t)(chunk * AC97_CHANNELS), last, 0);
        done_frames += chunk;
    }
    io_barrier(); /* PCM + BDL visible to DMA before the doorbell */

    (void)po_stop();
    po_reset_regs();
    hal_outl((uint16_t)(g_nabm + NABM_PO_BDBAR), (uint32_t)bdl_pa);
    hal_outb((uint16_t)(g_nabm + NABM_PO_LVI), (uint8_t)(entries - 1u));
    hal_outw((uint16_t)(g_nabm + NABM_PO_SR), (uint16_t)PO_SR_CLEAR);
    hal_outb((uint16_t)(g_nabm + NABM_PO_CR), (uint8_t)PO_CR_RPBM);

    /* First confirm the engine actually left the halted state (or
     * already finished): SR reads DCH=1 before start, and with a
     * single entry CELV is true from the outset, so completion must
     * not be judged until DCH has cleared or BCIS latched. */
    int rc = AC97_ERR_TIMEOUT;
    int finished = 0;
    wait_t w;
    wait_init(&w, 200, 4000);
    for (;;) {
        uint16_t sr = hal_inw((uint16_t)(g_nabm + NABM_PO_SR));
        if (sr & PO_SR_BCIS) {
            finished = 1;
            break;
        }
        if (!(sr & PO_SR_DCH))
            break; /* running */
        if (wait_expired(&w))
            break;
    }

    if (!finished) {
        /* Completion: halted at the last valid buffer. The deadline
         * is the tone duration plus generous slack for backend
         * pacing (e.g. QEMU wav), still strictly bounded. */
        int fifo_warned = 0;
        wait_init(&w, duration_ms + 3000u, 4000);
        for (;;) {
            uint16_t sr = hal_inw((uint16_t)(g_nabm + NABM_PO_SR));
            if ((sr & PO_SR_FIFOE) && !fifo_warned) {
                fifo_warned = 1;
                klog(LOG_WARN, "ac97", "PCM out FIFO error (SR=%x)",
                     (uint64_t)sr);
            }
            if ((sr & PO_SR_DCH)
                && (sr & (PO_SR_CELV | PO_SR_BCIS | PO_SR_LVBCI))) {
                finished = 1;
                break;
            }
            if ((sr & PO_SR_BCIS)
                && hal_inb((uint16_t)(g_nabm + NABM_PO_CIV))
                       == (uint8_t)(entries - 1u)
                && hal_inw((uint16_t)(g_nabm + NABM_PO_PICB)) == 0) {
                finished = 1; /* done, DCH just has not latched yet */
                break;
            }
            if (wait_expired(&w))
                break;
        }
    }

    if (finished) {
        rc = 0;
        klog(LOG_INFO, "ac97", "tone %u Hz %u ms done (%u BDL entries)",
             (uint64_t)freq_hz, (uint64_t)duration_ms,
             (uint64_t)entries);
    } else {
        klog(LOG_ERROR, "ac97",
             "tone %u Hz %u ms timed out SR=%x CIV=%u LVI=%u PICB=%u",
             (uint64_t)freq_hz, (uint64_t)duration_ms,
             (uint64_t)hal_inw((uint16_t)(g_nabm + NABM_PO_SR)),
             (uint64_t)hal_inb((uint16_t)(g_nabm + NABM_PO_CIV)),
             (uint64_t)hal_inb((uint16_t)(g_nabm + NABM_PO_LVI)),
             (uint64_t)hal_inw((uint16_t)(g_nabm + NABM_PO_PICB)));
    }

    if (po_stop() != 0) {
        /* Engine not halted: DMA may still read these pages.
         * Leak them and poison the device (review M9). */
        g_present = 0;
        g_playing = 0;
        return -1;
    }
    free_pages(pcm_pa, pcm_pages);
    free_pages(bdl_pa, 1);
    g_playing = 0;
    return rc;
}
