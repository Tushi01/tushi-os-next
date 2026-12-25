/* USB UHCI host controller + HID boot protocol driver (M9).
 *
 * Scope, deliberately narrow: one UHCI controller (PCI class
 * 0x0C/0x03/0x00, I/O BAR4, e.g. QEMU piix3-usb-uhci), its two root
 * hub ports, and HID boot-protocol keyboards/mice plugged directly
 * into them (no external hubs, no other device classes). That is
 * exactly what QEMU's usb-kbd / usb-mouse need and nothing more.
 *
 * The driver is polled, not interrupt-driven: USBINTR stays 0 and
 * the kernel calls uhci_poll() periodically (tick / kernel thread).
 * Completed interrupt-IN reports are translated into the shared
 * input ring via input_push_event() (drivers/input.h), so USB and
 * PS/2 input reach the display server as one stream.
 *
 * No hot-plug: devices are enumerated once in uhci_init(). A device
 * removed afterwards simply stops answering (its TD errors and is
 * re-armed, bounded); a device inserted afterwards is not seen
 * until reboot. Absence of controller or devices is a clean
 * degradation, never a panic or a hang: every hardware wait is
 * bounded.
 *
 * Call uhci_init() after pit_init() with interrupts enabled: port
 * reset / recovery delays are timed on pit_ticks() (with a bounded
 * spin fallback if the tick does not advance).
 *
 * The static-inline helpers below are pure (no hardware access) and
 * host-tested by tests/host/test_uhci.c. */
#ifndef TUSHI_DRIVERS_UHCI_H
#define TUSHI_DRIVERS_UHCI_H

#include <stdint.h>
#include "tushi/syscall.h"

/* Find the controller, reset it, build the frame list / queue heads,
 * enumerate both root ports and arm interrupt-IN transfers for every
 * HID boot keyboard/mouse found. Returns 0 when a UHCI controller
 * was found and started (even with no devices attached), negative
 * when there is no usable controller. Idempotent after success. */
int uhci_init(void);

/* Check every armed interrupt TD once; translate each completed
 * keyboard/mouse report into input events and re-arm the TD.
 * Returns the number of input events pushed (0 when idle or when no
 * controller/devices are present). Cheap when idle: one memory read
 * per device. Call periodically, e.g. every PIT tick. */
int uhci_poll(void);

int uhci_keyboard_present(void);
int uhci_mouse_present(void);
/* Successful HID reports received since init (errors not counted). */
uint64_t uhci_reports(void);

/* ---- pure helpers (host-testable) ---- */

/* UHCI TD token dword (UHCI spec 3.2.2): PID, device address,
 * endpoint, data toggle, maximum length. `len` is the byte count;
 * 0 encodes as the 0x7FF "null packet" value, anything else as
 * len-1. Callers keep len <= 1023 (control chunks by max packet). */
#define UHCI_PID_IN    0x69u
#define UHCI_PID_OUT   0xE1u
#define UHCI_PID_SETUP 0x2Du

static inline uint32_t uhci_td_token(uint32_t pid, uint32_t addr,
                                     uint32_t ep, uint32_t toggle,
                                     uint32_t len)
{
    uint32_t maxlen = (len == 0) ? 0x7FFu : (len - 1u) & 0x7FFu;
    return (pid & 0xFFu) | ((addr & 0x7Fu) << 8) | ((ep & 0xFu) << 15)
         | ((toggle & 1u) << 19) | (maxlen << 21);
}

/* TD control/status dword bits (UHCI spec 3.2.2). */
#define UHCI_TD_ACTLEN_MASK 0x000007FFu
#define UHCI_TD_BITSTUFF    (1u << 17)
#define UHCI_TD_CRC_TIMEOUT (1u << 18)
#define UHCI_TD_NAK         (1u << 19)
#define UHCI_TD_BABBLE      (1u << 20)
#define UHCI_TD_DBUFERR     (1u << 21)
#define UHCI_TD_STALLED     (1u << 22)
#define UHCI_TD_ACTIVE      (1u << 23)
#define UHCI_TD_IOC         (1u << 24)
#define UHCI_TD_IOS         (1u << 25)
#define UHCI_TD_LOWSPEED    (1u << 26)
#define UHCI_TD_CERR_SHIFT  27
#define UHCI_TD_SPD         (1u << 29)
/* Error bits that retire a TD. NAK is not an error: the TD stays
 * active and the controller retries it next frame. */
#define UHCI_TD_ERROR_MASK  (UHCI_TD_BITSTUFF | UHCI_TD_CRC_TIMEOUT \
                             | UHCI_TD_BABBLE | UHCI_TD_DBUFERR \
                             | UHCI_TD_STALLED)

/* Actual bytes transferred, decoded from a TD control/status dword:
 * the field holds count-1, with 0x7FF meaning "nothing yet". */
static inline int uhci_td_actlen(uint32_t ctrl)
{
    uint32_t v = ctrl & UHCI_TD_ACTLEN_MASK;
    return (v == 0x7FFu) ? 0 : (int)v + 1;
}

static inline int uhci_td_failed(uint32_t ctrl)
{
    return !(ctrl & UHCI_TD_ACTIVE) && (ctrl & UHCI_TD_ERROR_MASK) != 0;
}

/* HID boot keyboard modifier byte -> TUSHI_MOD_*. The GUI bits have
 * no TUSHI_MOD equivalent and are dropped. */
static inline uint32_t uhci_hid_mods(uint8_t modifier)
{
    uint32_t mods = 0;
    if (modifier & 0x11u) /* L/R Ctrl */
        mods |= TUSHI_MOD_CTRL;
    if (modifier & 0x22u) /* L/R Shift */
        mods |= TUSHI_MOD_SHIFT;
    if (modifier & 0x44u) /* L/R Alt */
        mods |= TUSHI_MOD_ALT;
    return mods;
}

/* HID usage page 0x07 (keyboard) -> TUSHI_KEY_* / ASCII, honouring
 * shift and caps like drivers/ps2_keys.h. Returns 0 for modifiers,
 * caps lock (tracked by the caller), and unmapped usages. */
static inline int32_t uhci_hid_usage_to_key(uint8_t usage, int shift,
                                            int caps)
{
    int upper = (shift != 0) ^ (caps != 0);
    if (usage >= 0x04 && usage <= 0x1D) { /* a..z */
        int32_t c = 'a' + (usage - 0x04);
        return upper ? c - 'a' + 'A' : c;
    }
    if (usage >= 0x1E && usage <= 0x27) { /* 1..9,0 */
        static const char plain[] = "1234567890";
        static const char shifted[] = "!@#$%^&*()";
        return shift ? shifted[usage - 0x1E] : plain[usage - 0x1E];
    }
    if (usage >= 0x3A && usage <= 0x45) /* F1..F12 */
        return TUSHI_KEY_F1 + (usage - 0x3A);
    if (usage >= 0x59 && usage <= 0x61) /* keypad 1..9 */
        return '1' + (usage - 0x59);
    switch (usage) {
    case 0x28: return TUSHI_KEY_ENTER;
    case 0x29: return TUSHI_KEY_ESC;
    case 0x2A: return TUSHI_KEY_BACKSPACE;
    case 0x2B: return TUSHI_KEY_TAB;
    case 0x2C: return ' ';
    case 0x2D: return shift ? '_' : '-';
    case 0x2E: return shift ? '+' : '=';
    case 0x2F: return shift ? '{' : '[';
    case 0x30: return shift ? '}' : ']';
    case 0x31: return shift ? '|' : '\\';
    case 0x33: return shift ? ':' : ';';
    case 0x34: return shift ? '"' : '\'';
    case 0x35: return shift ? '~' : '`';
    case 0x36: return shift ? '<' : ',';
    case 0x37: return shift ? '>' : '.';
    case 0x38: return shift ? '?' : '/';
    case 0x4A: return TUSHI_KEY_HOME;
    case 0x4C: return TUSHI_KEY_DELETE;
    case 0x4D: return TUSHI_KEY_END;
    case 0x4F: return TUSHI_KEY_RIGHT;
    case 0x50: return TUSHI_KEY_LEFT;
    case 0x51: return TUSHI_KEY_DOWN;
    case 0x52: return TUSHI_KEY_UP;
    case 0x54: return '/'; /* keypad operators */
    case 0x55: return '*';
    case 0x56: return '-';
    case 0x57: return '+';
    case 0x58: return TUSHI_KEY_ENTER; /* keypad enter */
    case 0x62: return '0'; /* keypad 0 */
    case 0x63: return '.'; /* keypad . */
    default: return 0;
    }
}

/* Boot keyboard report diff: usages that went down / up between the
 * previous and current 8-byte reports (slots 2..7; modifier and
 * reserved bytes are the caller's business). */
typedef struct {
    uint8_t down[6];
    uint8_t up[6];
    int n_down;
    int n_up;
} uhci_kbd_diff_t;

/* Returns 0 on success, -1 on NULL arguments or a rollover-error
 * report (any slot == 0x01, "too many keys"): the caller then keeps
 * the previous report as its baseline and emits nothing. */
static inline int uhci_kbd_diff(const uint8_t prev[8],
                                const uint8_t cur[8],
                                uhci_kbd_diff_t *out)
{
    if (!prev || !cur || !out)
        return -1;
    out->n_down = 0;
    out->n_up = 0;
    for (int i = 2; i < 8; i++)
        if (cur[i] == 0x01)
            return -1;
    for (int i = 2; i < 8; i++) {
        uint8_t u = cur[i];
        if (u == 0)
            continue;
        int seen = 0;
        for (int j = 2; j < 8; j++)
            if (prev[j] == u)
                seen = 1;
        for (int j = 0; j < out->n_down; j++)
            if (out->down[j] == u)
                seen = 1;
        if (!seen)
            out->down[out->n_down++] = u;
    }
    for (int i = 2; i < 8; i++) {
        uint8_t u = prev[i];
        if (u == 0 || u == 0x01)
            continue;
        int seen = 0;
        for (int j = 2; j < 8; j++)
            if (cur[j] == u)
                seen = 1;
        for (int j = 0; j < out->n_up; j++)
            if (out->up[j] == u)
                seen = 1;
        if (!seen)
            out->up[out->n_up++] = u;
    }
    return 0;
}

/* Apply a relative mouse delta, clamped to the 1280x800 desktop
 * (same bounds the task fixes for the USB mouse position). */
#define UHCI_MOUSE_MAX_X 1279
#define UHCI_MOUSE_MAX_Y 799

static inline void uhci_mouse_apply(int32_t x, int32_t y,
                                    int32_t dx, int32_t dy,
                                    int32_t *out_x, int32_t *out_y)
{
    x += dx;
    y += dy;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > UHCI_MOUSE_MAX_X) x = UHCI_MOUSE_MAX_X;
    if (y > UHCI_MOUSE_MAX_Y) y = UHCI_MOUSE_MAX_Y;
    *out_x = x;
    *out_y = y;
}

#endif /* TUSHI_DRIVERS_UHCI_H */
