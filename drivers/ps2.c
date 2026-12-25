/* PS/2 keyboard + mouse (i8042) — see ps2.h.
 *
 * Init follows the OSDev i8042 sequence: disable both ports, flush,
 * read/modify/write the configuration byte (IRQ1+IRQ12 on, clocks
 * on, scancode translation ON so we see set 1), enable ports,
 * keyboard reset+enable scanning, mouse set-defaults+enable
 * reporting. Every wait is bounded; a missing device degrades to
 * "no input" instead of hanging the boot.
 *
 * IRQ handlers only translate and enqueue; all policy (focus,
 * hit-testing) lives in the ring-3 display server.
 */
#include "ps2.h"
#include "ps2_keys.h"
#include "hal.h"
#include "idt.h"
#include "pic.h"
#include "pit.h"
#include "log.h"

#define PS2_DATA 0x60
#define PS2_STATUS 0x64
#define PS2_CMD 0x64
#define ST_OBF 0x01 /* output buffer full: data ready to read */
#define ST_IBF 0x02 /* input buffer full: wait before writing */
#define ST_AUX 0x20 /* data came from the mouse */

#define EV_RING 256
static tushi_input_event_t g_ring[EV_RING];
static volatile uint32_t g_head, g_tail; /* head=write, tail=read */
static uint64_t g_dropped;

static uint32_t g_mods; /* TUSHI_MOD_* current state (caps toggled) */
static int g_ext;       /* next scancode is 0xE0-prefixed */
static int32_t g_mouse_x, g_mouse_y;
static uint32_t g_mouse_buttons;
static uint32_t g_fb_w = 1280, g_fb_h = 800;
static uint8_t g_pkt[3];
static int g_pkt_len;

static void ev_push(const tushi_input_event_t *ev)
{
    uint32_t next = (g_head + 1) % EV_RING;
    if (next == g_tail) {
        /* Full: sacrifice the oldest mouse-move (never a key or
         * button transition, which would stick modifiers/drags). */
        g_dropped++;
        uint32_t idx = g_tail;
        int found = 0;
        while (idx != g_head) {
            if (g_ring[idx].type == TUSHI_EV_MOUSE_MOVE) {
                found = 1;
                break;
            }
            idx = (idx + 1) % EV_RING;
        }
        if (found) {
            while (idx != g_tail) {
                uint32_t prev = (idx + EV_RING - 1) % EV_RING;
                g_ring[idx] = g_ring[prev];
                idx = prev;
            }
        }
        g_tail = (g_tail + 1) % EV_RING;
    }
    g_ring[g_head] = *ev;
    g_head = next;
}

/* Shared input ring entry point (M9): USB HID events land in the
 * same ring as PS/2 so the display server sees one input stream.
 * Safe from task context with interrupts on: brief cli around the
 * ring mutation (IRQ handlers push too). */
int input_push_event(const tushi_input_event_t *ev)
{
    if (!ev)
        return -1;
    uint64_t flags = hal_read_rflags();
    hal_cli();
    ev_push(ev);
    if (flags & (1ULL << 9))
        hal_sti();
    return 0;
}

int ps2_poll_event(tushi_input_event_t *out)
{
    if (g_tail == g_head)
        return 0;
    *out = g_ring[g_tail];
    g_tail = (g_tail + 1) % EV_RING;
    return 1;
}

uint64_t ps2_events_dropped(void) { return g_dropped; }

static void kbd_byte(uint8_t code)
{
    {
        if (code == 0xE0) {
            g_ext = 1;
            return;
        }
        if (code == 0xE1) { /* pause key prefix: swallow */
            g_ext = 0;
            return;
        }
        int released = (code & 0x80) != 0;
        uint8_t make = code & 0x7F;
        int ext = g_ext;
        g_ext = 0;
        if (make == 0x3A && !released) { /* caps lock toggles */
            g_mods ^= TUSHI_MOD_CAPS;
            return;
        }
        uint32_t mod = ps2_scancode_modifier(make, ext);
        if (mod) {
            if (released)
                g_mods &= ~mod;
            else
                g_mods |= mod;
            return;
        }
        int32_t key = ps2_scancode_to_key(
            make, ext, (g_mods & TUSHI_MOD_SHIFT) != 0,
            (g_mods & TUSHI_MOD_CAPS) != 0);
        if (!key)
            return;
        tushi_input_event_t ev;
        ev.type = released ? TUSHI_EV_KEY_UP : TUSHI_EV_KEY_DOWN;
        ev.code = key;
        ev.x = g_mouse_x;
        ev.y = g_mouse_y;
        ev.buttons = g_mouse_buttons;
        ev.mods = g_mods;
        ev.tick = pit_ticks();
        ev_push(&ev);
    }
}

static void mouse_byte(uint8_t byte)
{
    {
        if (g_pkt_len == 0 && !(byte & 0x08))
            return; /* resync: first byte always has bit3 set */
        g_pkt[g_pkt_len++] = byte;
        if (g_pkt_len < 3)
            return;
        g_pkt_len = 0;
        uint8_t flags = g_pkt[0];
        if (flags & 0xC0)
            return; /* overflow: discard packet */
        int32_t dx = g_pkt[1] - ((flags & 0x10) ? 256 : 0);
        int32_t dy = g_pkt[2] - ((flags & 0x20) ? 256 : 0);
        g_mouse_x += dx;
        g_mouse_y -= dy; /* PS/2 Y grows upward, screen downward */
        if (g_mouse_x < 0) g_mouse_x = 0;
        if (g_mouse_y < 0) g_mouse_y = 0;
        if (g_mouse_x >= (int32_t)g_fb_w) g_mouse_x = (int32_t)g_fb_w - 1;
        if (g_mouse_y >= (int32_t)g_fb_h) g_mouse_y = (int32_t)g_fb_h - 1;
        uint32_t buttons = flags & 0x07;
        uint32_t changed = buttons ^ g_mouse_buttons;
        g_mouse_buttons = buttons;
        tushi_input_event_t ev;
        ev.x = g_mouse_x;
        ev.y = g_mouse_y;
        ev.buttons = buttons;
        ev.mods = g_mods;
        ev.tick = pit_ticks();
        if (changed) {
            for (int b = 0; b < 3; b++) {
                if (!(changed & (1u << b)))
                    return;
                ev.type = TUSHI_EV_MOUSE_BUTTON;
                ev.code = b;
                ev_push(&ev);
            }
        } else if (dx || dy) {
            ev.type = TUSHI_EV_MOUSE_MOVE;
            ev.code = 0;
            ev_push(&ev);
        }
    }
}

/* One drain for both IRQ lines: the i8042 output queue is shared,
 * so whichever IRQ fires routes each byte by its AUX bit instead
 * of discarding the other device's bytes. */
static void ps2_irq(regs_t *r)
{
    (void)r;
    while (hal_inb(PS2_STATUS) & ST_OBF) {
        uint8_t st = hal_inb(PS2_STATUS);
        uint8_t byte = hal_inb(PS2_DATA);
        if (st & ST_AUX)
            mouse_byte(byte);
        else
            kbd_byte(byte);
    }
}

/* ---- controller plumbing (bounded waits) ---- */

static int wait_write(void)
{
    for (int i = 0; i < 100000; i++) {
        if (!(hal_inb(PS2_STATUS) & ST_IBF))
            return 0;
        hal_pause();
    }
    return -1;
}
static int wait_read(void)
{
    for (int i = 0; i < 100000; i++) {
        if (hal_inb(PS2_STATUS) & ST_OBF)
            return 0;
        hal_pause();
    }
    return -1;
}
static int ctrl_cmd(uint8_t cmd)
{
    if (wait_write())
        return -1;
    hal_outb(PS2_CMD, cmd);
    return 0;
}
static int ctrl_write(uint8_t val)
{
    if (wait_write())
        return -1;
    hal_outb(PS2_DATA, val);
    return 0;
}
static int ctrl_read(uint8_t *out)
{
    if (wait_read())
        return -1;
    *out = hal_inb(PS2_DATA);
    return 0;
}
/* Send a byte to keyboard (aux=0) or mouse (aux=1), expect ACK. */
static int dev_cmd(int aux, uint8_t cmd)
{
    if (aux && ctrl_cmd(0xD4))
        return -1;
    if (ctrl_write(cmd))
        return -1;
    uint8_t resp;
    if (ctrl_read(&resp))
        return -1;
    return resp == 0xFA ? 0 : -1;
}

int ps2_init(uint32_t fb_w, uint32_t fb_h)
{
    if (fb_w >= 320 && fb_h >= 200) {
        g_fb_w = fb_w;
        g_fb_h = fb_h;
    }
    g_mouse_x = (int32_t)g_fb_w / 2;
    g_mouse_y = (int32_t)g_fb_h / 2;

    uint64_t flags = hal_read_rflags();
    hal_cli();
    ctrl_cmd(0xAD); /* disable keyboard port */
    ctrl_cmd(0xA7); /* disable mouse port */
    while (hal_inb(PS2_STATUS) & ST_OBF)
        (void)hal_inb(PS2_DATA); /* flush */
    uint8_t cfg = 0;
    if (ctrl_cmd(0x20) == 0)
        ctrl_read(&cfg);
    cfg |= 0x03;        /* IRQ1 + IRQ12 enable */
    cfg &= ~(0x30);     /* keyboard + mouse clocks on */
    cfg |= 0x40;        /* translation on: keyboard speaks set 1
                           (QEMU/PC keyboards emit set 2 natively;
                           the controller translates to set 1) */
    ctrl_cmd(0x60);
    ctrl_write(cfg);
    ctrl_cmd(0xAE); /* enable keyboard port */
    ctrl_cmd(0xA8); /* enable mouse port */

    int kbd_ok = dev_cmd(0, 0xF4) == 0; /* enable scanning */
    int mouse_ok = dev_cmd(1, 0xF6) == 0 && dev_cmd(1, 0xF4) == 0;
    while (hal_inb(PS2_STATUS) & ST_OBF)
        (void)hal_inb(PS2_DATA); /* drain stray ACKs/self-test bytes */

    irq_register(1, ps2_irq);
    irq_register(12, ps2_irq);
    irq_unmask(1);
    irq_unmask(12);
    if (flags & (1ULL << 9))
        hal_sti();
    klog(LOG_INFO, "ps2", "keyboard=%s mouse=%s at %ux%u",
         kbd_ok ? "ok" : "NOACK", mouse_ok ? "ok" : "NOACK",
         (uint64_t)g_fb_w, (uint64_t)g_fb_h);
    return kbd_ok ? 0 : -1;
}
