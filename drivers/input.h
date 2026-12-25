/* Shared input event sink (M7 PS/2 ring, M9 USB HID).
 *
 * Every input driver (PS/2 IRQ handlers, UHCI polling) translates its
 * hardware reports into tushi_input_event_t and pushes them here, so
 * the ring-3 display server sees one ordered input stream through
 * the INPUT_READ syscall regardless of the source device.
 *
 * The implementation lives in drivers/ps2.c, next to the ring it
 * feeds; it is safe to call from task context with interrupts on
 * (brief cli around the ring mutation, since IRQ handlers push too).
 * Returns 0 when queued, negative on a NULL event. When the ring is
 * full the oldest mouse-move is sacrificed before any key/button
 * transition (see ps2.c ev_push). */
#ifndef TUSHI_DRIVERS_INPUT_H
#define TUSHI_DRIVERS_INPUT_H

#include "tushi/syscall.h"

int input_push_event(const tushi_input_event_t *ev);

#endif /* TUSHI_DRIVERS_INPUT_H */
