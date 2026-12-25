/* PS/2 keyboard + mouse driver (i8042, M7).
 * IRQ1 keyboard (scancode set 1), IRQ12 mouse (3-byte packets).
 * Translated events land in a bounded ring; the display server is
 * the only consumer (INPUT_READ syscall, enforced in syscall.c). */
#ifndef TUSHI_DRIVERS_PS2_H
#define TUSHI_DRIVERS_PS2_H

#include <stdint.h>
#include "tushi/syscall.h"

/* Initialise controller, keyboard and mouse; unmask IRQ1/IRQ12.
 * fb_w/fb_h clamp the mouse position. Returns 0 when at least the
 * keyboard ACKed, negative when the controller did not respond. */
int ps2_init(uint32_t fb_w, uint32_t fb_h);

/* Pop one event; 1 when *out was filled, 0 when the ring is empty.
 * Caller serialises against IRQ (cli) if it sleeps on empty. */
int ps2_poll_event(tushi_input_event_t *out);
uint64_t ps2_events_dropped(void);

#endif /* TUSHI_DRIVERS_PS2_H */
