/* USB UHCI + HID boot protocol (M9) — see uhci.h for scope.
 *
 * Implementation notes:
 * - One queue-head chain hangs off every frame-list entry:
 *   control QH -> HID QH[0..3] -> terminate. The controller walks it
 *   every 1 ms frame; an idle interrupt TD NAKs and stays active
 *   until the device has a report, so polling uhci_poll() from the
 *   tick is enough and no IRQ line is needed (USBINTR = 0).
 *   bInterval is therefore not honoured as a lower bound: the HC
 *   retries a NAKed interrupt TD each frame. Harmless for two
 *   low-speed HID devices, and it keeps latency at one frame.
 * - Control transfers are TD chains (SETUP, DATA chunks of
 *   bMaxPacketSize0, STATUS) linked depth-first on the control QH.
 *   Toggles: SETUP=DATA0, data starts DATA1 and alternates,
 *   STATUS=DATA1, per USB spec 8.5.3.
 * - Interrupt endpoint toggles are tracked in software: the HC does
 *   not rewrite the TD token, so after each successful report the
 *   toggle flips before the TD is re-armed. After an error the TD
 *   is unlinked and only re-armed once the frame number has moved
 *   on, so the HC cannot be reading the TD while it is rewritten.
 * - All DMA structures live in two contiguous frames (UHCI is a
 *   32-bit DMA master): frame list, QHs, TDs, setup/data bounce
 *   buffers and per-device report buffers. Nothing is allocated
 *   after init.
 * - Every wait is bounded (tick deadline plus an iteration cap, in
 *   case the tick is not advancing yet). A missing or wedged device
 *   degrades to "no USB input", never a hang or panic. */
#include "uhci.h"
#include "input.h"
#include "pci.h"
#include "hal.h"
#include "pit.h"
#include "kernel.h"
#include "log.h"

/* UHCI I/O registers (UHCI spec 2.1). */
#define REG_USBCMD    0x00
#define REG_USBSTS    0x02
#define REG_USBINTR   0x04
#define REG_FRNUM     0x06
#define REG_FLBASEADD 0x08
#define REG_SOFMOD    0x0C
#define REG_PORTSC(n) (0x10 + 2 * (n))

#define CMD_RS     0x0001 /* run/stop */
#define CMD_HCRESET 0x0002
#define CMD_GRESET 0x0004
#define CMD_CF     0x0040 /* configure flag */
#define CMD_MAXP   0x0080 /* 64-byte max packet (full speed) */

#define STS_USBINT 0x0001
#define STS_ERROR  0x0002
#define STS_RD     0x0004
#define STS_HSE    0x0008 /* host system error */
#define STS_HCPE   0x0010 /* host controller process error */
#define STS_HCH    0x0020 /* halted (read-only) */

#define PORT_CCS  0x0001 /* current connect status */
#define PORT_CSC  0x0002 /* connect status change (write-1-clear) */
#define PORT_PED  0x0004 /* port enabled */
#define PORT_PEDC 0x0008 /* port enable change (write-1-clear) */
#define PORT_RD   0x0040 /* resume detect */
#define PORT_LSDA 0x0100 /* low-speed device attached */
#define PORT_PR   0x0200 /* port reset */
#define PORT_SUSP 0x0400 /* suspend */

/* PCI legacy-support register: writing the write-clear mask with a
 * zero low byte disables SMI/trap legacy emulation (PIIX). */
#define PCI_USBLEGSUP 0xC0
#define USBLEGSUP_OFF 0x8F00

/* Link-pointer bits (frame list, QH, TD). */
#define LINK_T  0x1u /* terminate */
#define LINK_Q  0x2u /* points to a QH */
#define LINK_VF 0x4u /* depth-first (TD chains) */

#define HID_MAX 4        /* QHs pre-built in the chain */
#define DATA_MAX 512     /* control data bounce buffer */
#define CTRL_TD_MAX 72   /* setup + 512/8 data + status = 66 */
#define DMA_PAGES 2

/* DMA layout inside the two frames. */
#define OFF_FRAMELIST 0x0000 /* 1024 x u32 */
#define OFF_CTRL_QH   0x1000
#define OFF_HID_QH    0x1010 /* HID_MAX x 16 */
#define OFF_CTRL_TD   0x1100 /* CTRL_TD_MAX x 16 */
#define OFF_HID_TD    0x1600 /* HID_MAX x 16 */
#define OFF_SETUP     0x1700 /* 8 bytes */
#define OFF_DATA      0x1800 /* DATA_MAX bytes */
#define OFF_REPORT    0x1A00 /* HID_MAX x 8 */

typedef struct {
    volatile uint32_t link;
    volatile uint32_t elem;
} uhci_qh_t;

typedef struct {
    volatile uint32_t link;
    volatile uint32_t ctrl;
    volatile uint32_t token;
    volatile uint32_t buffer;
} uhci_td_t;

typedef struct {
    int present;
    int is_mouse;
    uint8_t addr, ep, iface, lowspeed;
    uint8_t toggle;        /* next interrupt-IN data toggle */
    uint32_t report_len;   /* TD max length (<= 8) */
    int armed;
    int rearm_pending;     /* errored: wait one frame, then re-arm */
    uint16_t frame_at_error;
    uint64_t tick_at_error;
    uint64_t errors;
    int reported;          /* first report logged (boot-test marker) */
    uint8_t prev_report[8];
    uint32_t prev_buttons; /* mouse */
    int caps;              /* keyboard */
    int32_t down_code[128]; /* code emitted per usage, for key-up */
} hid_dev_t;

static uint16_t g_io;          /* BAR4 I/O base, 0 = no controller */
static int g_ready;
static uint64_t g_dma_pa;
static uint8_t *g_dma;
static hid_dev_t g_hid[HID_MAX];
static uint64_t g_reports;
static int g_hse_logged;

/* Shared mouse state (clamped to the 1280x800 desktop) and the last
 * keyboard modifier state, stamped onto every event like ps2.c. */
static int32_t g_mouse_x = 640, g_mouse_y = 400;
static uint32_t g_mouse_buttons;
static uint32_t g_mods;

static void mb(void)
{
    __asm__ volatile("" ::: "memory");
}

static uint32_t dma_pa(uint32_t off)
{
    return (uint32_t)(g_dma_pa + off);
}

static uhci_qh_t *ctrl_qh(void)
{
    return (uhci_qh_t *)(g_dma + OFF_CTRL_QH);
}

static uhci_qh_t *hid_qh(int i)
{
    return (uhci_qh_t *)(g_dma + OFF_HID_QH + 16 * i);
}

static uhci_td_t *ctrl_td(int i)
{
    return (uhci_td_t *)(g_dma + OFF_CTRL_TD + 16 * i);
}

static uhci_td_t *hid_td(int i)
{
    return (uhci_td_t *)(g_dma + OFF_HID_TD + 16 * i);
}

/* Bounded delay: pit_ticks() deadline when the tick is running, an
 * iteration cap so a frozen tick (interrupts not yet enabled) can
 * never hang the boot. The cap is deliberately generous; with the
 * tick running the deadline always wins. */
static void delay_ms(uint32_t ms)
{
    uint32_t hz = pit_hz();
    uint64_t deadline = 0;
    if (hz)
        deadline = pit_ticks() + (ms * (uint64_t)hz + 999) / 1000;
    uint64_t cap = (uint64_t)ms * 500000u + 100000u;
    for (uint64_t i = 0; i < cap; i++) {
        if (hz && pit_ticks() >= deadline)
            return;
        hal_pause();
    }
}

static uint16_t rd16(uint16_t reg)
{
    return hal_inw((uint16_t)(g_io + reg));
}

static void wr16(uint16_t reg, uint16_t value)
{
    hal_outw((uint16_t)(g_io + reg), value);
}

/* One control transfer on endpoint 0. `setup` is the 8-byte setup
 * packet; `data`/`len`/`dir_in` describe the optional data stage
 * (len <= DATA_MAX). Returns bytes actually transferred in the data
 * stage, or -1 on error/timeout. Only used during enumeration, so
 * it may wait (bounded) for completion. */
static int control_transfer(uint8_t addr, int lowspeed, uint32_t mps,
                            const uint8_t setup[8], uint8_t *data,
                            uint32_t len, int dir_in)
{
    if (len > DATA_MAX || (len && !data))
        return -1;
    if (mps < 8 || mps > 64)
        mps = 8;
    uint8_t *setup_buf = g_dma + OFF_SETUP;
    uint8_t *data_buf = g_dma + OFF_DATA;
    memcpy(setup_buf, setup, 8);
    if (len && !dir_in)
        memcpy(data_buf, data, len);

    uint32_t ls = lowspeed ? UHCI_TD_LOWSPEED : 0;
    int n = 0;
    uhci_td_t *td = ctrl_td(n++);
    td->token = uhci_td_token(UHCI_PID_SETUP, addr, 0, 0, 8);
    td->buffer = dma_pa(OFF_SETUP);
    td->ctrl = UHCI_TD_ACTLEN_MASK | UHCI_TD_ACTIVE
             | (3u << UHCI_TD_CERR_SHIFT) | ls;
    uint32_t toggle = 1;
    for (uint32_t off = 0; off < len; ) {
        uint32_t chunk = len - off;
        if (chunk > mps)
            chunk = mps;
        td = ctrl_td(n++);
        td->token = uhci_td_token(dir_in ? UHCI_PID_IN : UHCI_PID_OUT,
                                  addr, 0, toggle, chunk);
        td->buffer = dma_pa(OFF_DATA + off);
        td->ctrl = UHCI_TD_ACTLEN_MASK | UHCI_TD_ACTIVE
                 | (3u << UHCI_TD_CERR_SHIFT) | ls;
        toggle ^= 1;
        off += chunk;
    }
    int data_tds = n - 1;
    td = ctrl_td(n++);
    td->token = uhci_td_token(dir_in ? UHCI_PID_OUT : UHCI_PID_IN,
                              addr, 0, 1, 0);
    td->buffer = 0;
    td->ctrl = UHCI_TD_ACTLEN_MASK | UHCI_TD_ACTIVE
             | (3u << UHCI_TD_CERR_SHIFT) | ls;
    for (int i = 0; i < n; i++)
        ctrl_td(i)->link = (i + 1 < n)
            ? dma_pa(OFF_CTRL_TD + 16 * (uint32_t)(i + 1)) | LINK_VF
            : LINK_T;
    mb();
    ctrl_qh()->elem = dma_pa(OFF_CTRL_TD);
    mb();

    /* Wait for the status TD, watching for an earlier TD retiring
     * with an error (the queue halts there; the status TD would
     * stay active forever). Bounded by tick deadline + cap. */
    uint32_t hz = pit_hz();
    uint64_t deadline = hz ? pit_ticks() + hz / 2 + 1 : 0;
    int result = -1;
    for (uint64_t i = 0; i < 50000000u; i++) {
        int failed = 0;
        for (int j = 0; j < n; j++)
            if (uhci_td_failed(ctrl_td(j)->ctrl))
                failed = 1;
        if (failed)
            break;
        if (!(ctrl_td(n - 1)->ctrl & UHCI_TD_ACTIVE)) {
            result = 0;
            for (int j = 0; j < data_tds; j++)
                result += uhci_td_actlen(ctrl_td(1 + j)->ctrl);
            if (result > (int)len)
                result = (int)len;
            break;
        }
        if (hz && pit_ticks() > deadline)
            break;
        hal_pause();
    }
    /* Unlink before the TDs are reused; on error the HC may still
     * be looking at the halted queue, so give it a frame or two. */
    ctrl_qh()->elem = LINK_T;
    mb();
    if (result < 0) {
        delay_ms(2);
        return -1;
    }
    if (len && dir_in)
        memcpy(data, data_buf, (size_t)result);
    return result;
}

static void make_setup(uint8_t setup[8], uint8_t req_type, uint8_t req,
                       uint16_t value, uint16_t index, uint16_t len)
{
    setup[0] = req_type;
    setup[1] = req;
    setup[2] = (uint8_t)value;
    setup[3] = (uint8_t)(value >> 8);
    setup[4] = (uint8_t)index;
    setup[5] = (uint8_t)(index >> 8);
    setup[6] = (uint8_t)len;
    setup[7] = (uint8_t)(len >> 8);
}

/* Standard/class requests used by enumeration. Each returns the
 * control_transfer result (>= 0) or -1. */
static int get_descriptor(uint8_t addr, int ls, uint32_t mps,
                          uint8_t type, uint8_t *buf, uint32_t len)
{
    uint8_t setup[8];
    make_setup(setup, 0x80, 6, (uint16_t)(type << 8), 0,
               (uint16_t)len);
    return control_transfer(addr, ls, mps, setup, buf, len, 1);
}

static int no_data_request(uint8_t addr, int ls, uint32_t mps,
                           uint8_t req_type, uint8_t req,
                           uint16_t value, uint16_t index)
{
    uint8_t setup[8];
    make_setup(setup, req_type, req, value, index, 0);
    return control_transfer(addr, ls, mps, setup, NULL, 0, 0);
}

static void arm_hid(int i)
{
    hid_dev_t *d = &g_hid[i];
    uhci_td_t *td = hid_td(i);
    td->link = LINK_T;
    td->token = uhci_td_token(UHCI_PID_IN, d->addr, d->ep, d->toggle,
                              d->report_len);
    td->buffer = dma_pa(OFF_REPORT + 8 * (uint32_t)i);
    td->ctrl = UHCI_TD_ACTLEN_MASK | UHCI_TD_ACTIVE
             | (3u << UHCI_TD_CERR_SHIFT)
             | (d->lowspeed ? UHCI_TD_LOWSPEED : 0);
    mb();
    hid_qh(i)->elem = dma_pa(OFF_HID_TD + 16 * (uint32_t)i);
    mb();
    d->armed = 1;
    d->rearm_pending = 0;
}

/* Reset one root port and enumerate whatever is attached. Returns
 * the number of HID devices armed (0 = empty or non-HID device,
 * negative = enumeration failed; either way the other port is
 * still tried). */
static int enumerate_port(int port, uint8_t addr)
{
    uint16_t reg = (uint16_t)REG_PORTSC(port);
    uint16_t sc = rd16(reg);
    if (!(sc & PORT_CCS))
        return 0;
    /* Port reset: assert PR >= 10 ms (50 used), deassert, let the
     * device recover, then enable. Change bits are write-1-clear,
     * so they are masked out of every write except the final clear. */
    uint16_t base = (uint16_t)(sc & ~(PORT_CSC | PORT_PEDC | PORT_PR));
    wr16(reg, (uint16_t)(base | PORT_PR));
    delay_ms(50);
    wr16(reg, base);
    delay_ms(10);
    wr16(reg, (uint16_t)(base | PORT_PED | PORT_CSC | PORT_PEDC));
    delay_ms(2);
    sc = rd16(reg);
    if (!(sc & PORT_CCS) || !(sc & PORT_PED)) {
        klog(LOG_WARN, "uhci", "port %u: reset failed (portsc=%x)",
             (uint64_t)port, (uint64_t)sc);
        return -1;
    }
    int lowspeed = (sc & PORT_LSDA) != 0;
    /* Descriptor staging, separate from the DMA bounce buffer the
     * control transfer copies through. Enumeration is init-only
     * and single-threaded, so a static buffer is fine. */
    static uint8_t desc[DATA_MAX];
    uint8_t *buf = desc;

    /* First 8 bytes at address 0 with the minimum max-packet, to
     * learn bMaxPacketSize0 before addressing the device. */
    if (get_descriptor(0, lowspeed, 8, 1, buf, 8) < 8
        || buf[0] < 18 || buf[1] != 1) {
        klog(LOG_WARN, "uhci", "port %u: no device descriptor",
             (uint64_t)port);
        return -1;
    }
    uint32_t mps = buf[7];
    if (mps != 8 && mps != 16 && mps != 32 && mps != 64)
        mps = 8;
    if (no_data_request(0, lowspeed, mps, 0x00, 5, addr, 0) < 0) {
        klog(LOG_WARN, "uhci", "port %u: SET_ADDRESS failed",
             (uint64_t)port);
        return -1;
    }
    delay_ms(2); /* address recovery time */
    if (get_descriptor(addr, lowspeed, mps, 1, buf, 18) < 18
        || buf[1] != 1) {
        klog(LOG_WARN, "uhci", "port %u: device descriptor failed",
             (uint64_t)port);
        return -1;
    }
    klog(LOG_INFO, "uhci",
         "port %u: addr %u %s vid=%x pid=%x class=%u",
         (uint64_t)port, (uint64_t)addr,
         lowspeed ? "low-speed" : "full-speed",
         (uint64_t)(buf[8] | (buf[9] << 8)),
         (uint64_t)(buf[10] | (buf[11] << 8)), (uint64_t)buf[4]);

    if (get_descriptor(addr, lowspeed, mps, 2, buf, 9) < 9
        || buf[1] != 2) {
        klog(LOG_WARN, "uhci", "port %u: config descriptor failed",
             (uint64_t)port);
        return -1;
    }
    uint32_t total = (uint32_t)(buf[2] | (buf[3] << 8));
    uint8_t cfg_value = buf[5];
    if (total < 9)
        return -1;
    if (total > DATA_MAX) {
        klog(LOG_WARN, "uhci",
             "port %u: config %u bytes, parsing first %u",
             (uint64_t)port, (uint64_t)total, (uint64_t)DATA_MAX);
        total = DATA_MAX;
    }
    int got = get_descriptor(addr, lowspeed, mps, 2, buf, total);
    if (got < 9)
        return -1;

    /* Walk the configuration: remember HID boot interfaces and
     * their first interrupt-IN endpoint. Descriptor lengths are
     * validated so a malformed device cannot walk us off the
     * buffer. */
    struct { uint8_t iface, proto, ep; uint32_t maxpacket; }
        cand[HID_MAX];
    int n_cand = 0;
    int cur_hid = 0;
    uint8_t cur_iface = 0, cur_proto = 0;
    for (int off = 0; off + 2 <= got; ) {
        uint8_t dlen = buf[off];
        uint8_t dtype = buf[off + 1];
        if (dlen < 2 || off + dlen > got)
            break;
        if (dtype == 4 && dlen >= 9) { /* interface */
            cur_iface = buf[off + 2];
            cur_proto = buf[off + 7];
            cur_hid = buf[off + 5] == 3 && buf[off + 6] == 1
                   && (cur_proto == 1 || cur_proto == 2);
        } else if (dtype == 5 && dlen >= 7 && cur_hid
                   && n_cand < HID_MAX) { /* endpoint */
            uint8_t ep = buf[off + 2];
            if ((ep & 0x80) && (buf[off + 3] & 3) == 3) {
                int dup = 0;
                for (int i = 0; i < n_cand; i++)
                    if (cand[i].iface == cur_iface)
                        dup = 1;
                if (!dup) {
                    cand[n_cand].iface = cur_iface;
                    cand[n_cand].proto = cur_proto;
                    cand[n_cand].ep = (uint8_t)(ep & 0x0F);
                    cand[n_cand].maxpacket =
                        (uint32_t)(buf[off + 4] | (buf[off + 5] << 8))
                        & 0x7FFu;
                    n_cand++;
                }
            }
        }
        off += dlen;
    }
    if (n_cand == 0) {
        klog(LOG_INFO, "uhci", "port %u: not a HID boot device, ignored",
             (uint64_t)port);
        return 0;
    }
    if (no_data_request(addr, lowspeed, mps, 0x00, 9, cfg_value, 0) < 0) {
        klog(LOG_WARN, "uhci", "port %u: SET_CONFIGURATION failed",
             (uint64_t)port);
        return -1;
    }
    int armed = 0;
    for (int c = 0; c < n_cand; c++) {
        int slot = -1;
        for (int i = 0; i < HID_MAX; i++)
            if (!g_hid[i].present) {
                slot = i;
                break;
            }
        if (slot < 0)
            break;
        /* Boot protocol + report-on-change idle. Best effort: a
         * boot-only device may stall SET_PROTOCOL and still work. */
        if (no_data_request(addr, lowspeed, mps, 0x21, 0x0B, 0,
                            cand[c].iface) < 0)
            klog(LOG_WARN, "uhci",
                 "port %u iface %u: SET_PROTOCOL stalled, continuing",
                 (uint64_t)port, (uint64_t)cand[c].iface);
        (void)no_data_request(addr, lowspeed, mps, 0x21, 0x0A, 0,
                              cand[c].iface);
        hid_dev_t *d = &g_hid[slot];
        memset(d, 0, sizeof(*d));
        d->present = 1;
        d->is_mouse = cand[c].proto == 2;
        d->addr = addr;
        d->ep = cand[c].ep;
        d->iface = cand[c].iface;
        d->lowspeed = (uint8_t)lowspeed;
        d->toggle = 0; /* DATA0 after SET_CONFIGURATION */
        d->report_len = cand[c].maxpacket;
        if (d->report_len == 0 || d->report_len > 8)
            d->report_len = 8;
        arm_hid(slot);
        armed++;
        klog(LOG_INFO, "uhci", "port %u: HID %s iface %u ep %u armed",
             (uint64_t)port, d->is_mouse ? "mouse" : "keyboard",
             (uint64_t)d->iface, (uint64_t)d->ep);
    }
    return armed;
}

int uhci_init(void)
{
    if (g_ready)
        return 0;
    static pci_device_t devs[128];
    int n = pci_scan(devs, 128);
    const pci_device_t *uhci = NULL;
    for (int i = 0; i < n; i++)
        if (devs[i].class_code == 0x0C && devs[i].subclass == 0x03
            && devs[i].prog_if == 0x00) {
            uhci = &devs[i];
            break;
        }
    if (!uhci) {
        klog(LOG_INFO, "uhci", "no UHCI controller found");
        return -1;
    }
    pci_bar_t bar;
    if (pci_bar_decode(uhci->bar[4], 0, &bar) != 0 || !bar.is_io
        || bar.addr == 0 || bar.addr > 0xFFFF) {
        klog(LOG_WARN, "uhci", "BAR4 is not a usable I/O BAR");
        return -1;
    }
    g_io = (uint16_t)bar.addr;
    pci_enable_bus_master(uhci);
    pci_config_write16(uhci->bus, uhci->dev, uhci->fn,
                       PCI_USBLEGSUP, USBLEGSUP_OFF);

    if (!g_dma) {
        uint64_t pa = frames_alloc_contiguous(DMA_PAGES);
        if (!pa) {
            klog(LOG_WARN, "uhci", "DMA allocation failed");
            return -2;
        }
        if (pa + DMA_PAGES * 4096ull > 0xFFFFFFFFull) {
            for (int i = 0; i < DMA_PAGES; i++)
                frame_free(pa + (uint64_t)i * 4096);
            klog(LOG_WARN, "uhci", "DMA above 4 GiB, UHCI cannot use it");
            return -2;
        }
        g_dma_pa = pa;
        g_dma = phys_ptr(pa);
    }
    memset(g_dma, 0, DMA_PAGES * 4096);
    memset(g_hid, 0, sizeof(g_hid));
    g_reports = 0;

    /* QH chain: control -> HID[0..3] -> terminate; every frame
     * list entry points at the control QH. Elements start empty. */
    ctrl_qh()->link = dma_pa(OFF_HID_QH) | LINK_Q;
    ctrl_qh()->elem = LINK_T;
    for (int i = 0; i < HID_MAX; i++) {
        hid_qh(i)->link = (i + 1 < HID_MAX)
            ? dma_pa(OFF_HID_QH + 16 * (uint32_t)(i + 1)) | LINK_Q
            : LINK_T;
        hid_qh(i)->elem = LINK_T;
    }
    uint32_t *frames = (uint32_t *)(g_dma + OFF_FRAMELIST);
    for (int i = 0; i < 1024; i++)
        frames[i] = dma_pa(OFF_CTRL_QH) | LINK_Q;
    mb();

    /* Controller reset sequence (UHCI spec 2.1.1): global reset,
     * host-controller reset, then program frame list and run.
     * Interrupts stay masked; this driver polls. */
    wr16(REG_USBINTR, 0);
    wr16(REG_USBCMD, CMD_GRESET);
    delay_ms(10);
    wr16(REG_USBCMD, 0);
    delay_ms(2);
    wr16(REG_USBCMD, CMD_HCRESET);
    int cleared = 0;
    for (int i = 0; i < 100; i++) {
        if (!(rd16(REG_USBCMD) & CMD_HCRESET)) {
            cleared = 1;
            break;
        }
        delay_ms(1);
    }
    if (!cleared) {
        klog(LOG_WARN, "uhci", "HCRESET did not clear");
        return -3;
    }
    hal_outl((uint16_t)(g_io + REG_FLBASEADD), dma_pa(OFF_FRAMELIST));
    wr16(REG_FRNUM, 0);
    hal_outb((uint16_t)(g_io + REG_SOFMOD), 0x40);
    wr16(REG_USBSTS, 0x003F); /* clear pending status */
    wr16(REG_USBCMD, CMD_RS | CMD_CF | CMD_MAXP);
    int running = 0;
    for (int i = 0; i < 100; i++) {
        if (!(rd16(REG_USBSTS) & STS_HCH)) {
            running = 1;
            break;
        }
        delay_ms(1);
    }
    if (!running) {
        klog(LOG_WARN, "uhci", "controller did not start");
        return -3;
    }
    g_ready = 1;
    klog(LOG_INFO, "uhci", "controller at io=%x running",
         (uint64_t)g_io);
    (void)enumerate_port(0, 1);
    (void)enumerate_port(1, 2);
    klog(LOG_INFO, "uhci", "keyboard=%s mouse=%s",
         uhci_keyboard_present() ? "yes" : "no",
         uhci_mouse_present() ? "yes" : "no");
    return 0;
}

static int push_event(uint32_t type, int32_t code, uint32_t buttons)
{
    tushi_input_event_t ev;
    ev.type = type;
    ev.code = code;
    ev.x = g_mouse_x;
    ev.y = g_mouse_y;
    ev.buttons = buttons;
    ev.mods = g_mods;
    ev.tick = pit_ticks();
    return input_push_event(&ev) == 0 ? 1 : 0;
}

static int process_keyboard(hid_dev_t *d, const uint8_t report[8])
{
    uhci_kbd_diff_t diff;
    if (uhci_kbd_diff(d->prev_report, report, &diff) != 0)
        return 0; /* rollover error: keep the previous baseline */
    for (int i = 0; i < diff.n_down; i++)
        if (diff.down[i] == 0x39) /* caps lock toggles, no event */
            d->caps = !d->caps;
    g_mods = uhci_hid_mods(report[0])
           | (d->caps ? TUSHI_MOD_CAPS : 0);
    int shift = (g_mods & TUSHI_MOD_SHIFT) != 0;
    int events = 0;
    for (int i = 0; i < diff.n_up; i++) {
        uint8_t u = diff.up[i];
        int32_t code = (u < 128 && d->down_code[u])
            ? d->down_code[u]
            : uhci_hid_usage_to_key(u, shift, d->caps);
        if (u < 128)
            d->down_code[u] = 0;
        if (code)
            events += push_event(TUSHI_EV_KEY_UP, code,
                                 g_mouse_buttons);
    }
    for (int i = 0; i < diff.n_down; i++) {
        uint8_t u = diff.down[i];
        int32_t code = uhci_hid_usage_to_key(u, shift, d->caps);
        if (u < 128)
            d->down_code[u] = code;
        if (code)
            events += push_event(TUSHI_EV_KEY_DOWN, code,
                                 g_mouse_buttons);
    }
    memcpy(d->prev_report, report, 8);
    return events;
}

static int process_mouse(hid_dev_t *d, const uint8_t report[8],
                         int len)
{
    if (len < 3)
        return 0;
    uint32_t buttons = report[0] & 0x07u;
    int32_t dx = (int8_t)report[1];
    int32_t dy = (int8_t)report[2]; /* boot mouse: +y is down */
    uhci_mouse_apply(g_mouse_x, g_mouse_y, dx, dy,
                     &g_mouse_x, &g_mouse_y);
    uint32_t changed = buttons ^ d->prev_buttons;
    d->prev_buttons = buttons;
    g_mouse_buttons = buttons;
    int events = 0;
    if (changed) {
        /* Same convention as ps2.c: one MOUSE_BUTTON per changed
         * button, carrying the new position and button mask. */
        for (int b = 0; b < 3; b++)
            if (changed & (1u << b))
                events += push_event(TUSHI_EV_MOUSE_BUTTON, b,
                                     buttons);
    } else if (dx || dy) {
        events += push_event(TUSHI_EV_MOUSE_MOVE, 0, buttons);
    }
    return events;
}

int uhci_poll(void)
{
    if (!g_ready)
        return 0;
    uint16_t sts = rd16(REG_USBSTS);
    if (sts & 0x001F)
        wr16(REG_USBSTS, (uint16_t)(sts & 0x001F));
    if ((sts & (STS_HSE | STS_HCPE)) && !g_hse_logged) {
        g_hse_logged = 1;
        klog(LOG_WARN, "uhci", "host error status=%x", (uint64_t)sts);
    }
    int events = 0;
    for (int i = 0; i < HID_MAX; i++) {
        hid_dev_t *d = &g_hid[i];
        if (!d->present)
            continue;
        if (d->rearm_pending) {
            /* One frame must pass before rewriting the TD; the
             * tick check covers a poll cadence that happens to
             * land on the same frame number 1024 frames later. */
            if ((rd16(REG_FRNUM) & 0x03FF)
                    != (d->frame_at_error & 0x03FF)
                || pit_ticks() >= d->tick_at_error + 2)
                arm_hid(i);
            continue;
        }
        if (!d->armed)
            continue;
        uint32_t ctrl = hid_td(i)->ctrl;
        if (ctrl & UHCI_TD_ACTIVE)
            continue;
        d->armed = 0;
        hid_qh(i)->elem = LINK_T;
        mb();
        if (uhci_td_failed(ctrl)) {
            d->errors++;
            if (d->errors <= 3 || d->errors % 100 == 0)
                klog(LOG_WARN, "uhci",
                     "HID %s TD error ctrl=%x (count %u)",
                     d->is_mouse ? "mouse" : "keyboard",
                     (uint64_t)ctrl, d->errors);
            /* Toggle unchanged; re-arm after the frame moves on
             * so the HC is not reading this TD while we rewrite
             * it. A removed device errors forever, bounded to one
             * attempt per frame, and never blocks the other one. */
            d->rearm_pending = 1;
            d->frame_at_error = (uint16_t)(rd16(REG_FRNUM) & 0x03FF);
            d->tick_at_error = pit_ticks();
            continue;
        }
        g_reports++;
        if (!d->reported) {
            d->reported = 1;
            klog(LOG_INFO, "uhci", "first HID %s report received",
                 d->is_mouse ? "mouse" : "keyboard");
        }
        int len = uhci_td_actlen(ctrl);
        if (len > 8)
            len = 8;
        uint8_t report[8] = {0};
        memcpy(report, g_dma + OFF_REPORT + 8 * i, (size_t)len);
        d->toggle ^= 1;
        events += d->is_mouse ? process_mouse(d, report, len)
                              : process_keyboard(d, report);
        arm_hid(i);
    }
    return events;
}

int uhci_keyboard_present(void)
{
    for (int i = 0; i < HID_MAX; i++)
        if (g_hid[i].present && !g_hid[i].is_mouse)
            return 1;
    return 0;
}

int uhci_mouse_present(void)
{
    for (int i = 0; i < HID_MAX; i++)
        if (g_hid[i].present && g_hid[i].is_mouse)
            return 1;
    return 0;
}

uint64_t uhci_reports(void)
{
    return g_reports;
}
