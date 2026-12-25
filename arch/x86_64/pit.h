/* 8254 PIT (Programmable Interval Timer), channel 0.
 *
 * The M2 system tick: a square wave on IRQ0 at a configurable rate.
 * The local APIC timer / HPET replaces it in a later milestone;
 * callers only see a monotonically increasing tick counter. */
#ifndef TUSHI_ARCH_X86_64_PIT_H
#define TUSHI_ARCH_X86_64_PIT_H

#include <stdint.h>

/* Program channel 0 in mode 3 (square wave) at `hz` (divisor
 * 1193182/hz, clamped to 1..65535), register the IRQ0 handler and
 * unmask IRQ0 on the PIC. Does not sti: the caller enables
 * interrupts when the rest of the kernel is ready. The actual rate
 * is 1193182/divisor, which approximates `hz`. */
void pit_init(uint32_t hz);

/* Optional callback invoked from the IRQ0 handler after the tick
 * increment (scheduler preemption hook, M3). Runs with IF=0. */
void pit_set_tick_callback(void (*cb)(void));

/* Advance the system tick (called by the PIT IRQ0 handler in PIC
 * mode and by the BSP LAPIC timer handler in APIC mode). */
void pit_tick_isr(void);

/* System ticks since pit_init() (100 Hz; source is PIT or LAPIC
 * timer depending on interrupt mode). Wraps after 2^64. */
uint64_t pit_ticks(void);

/* The rate requested in pit_init(), in Hz (0 before init). */
uint32_t pit_hz(void);

#endif /* TUSHI_ARCH_X86_64_PIT_H */
