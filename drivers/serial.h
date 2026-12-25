/* COM1 serial console driver (16550 UART, 115200 8N1).
 * The kernel's primary log sink and the automated tests' oracle.
 * M5 adds interrupt-driven receive (IRQ4) into a ring buffer so
 * ring-3 stdin (the native shell) reads real UART input. */
#ifndef TUSHI_DRIVERS_SERIAL_H
#define TUSHI_DRIVERS_SERIAL_H

#include <stdint.h>

void serial_init(void);
void serial_putc(char c);
void serial_puts(const char *s); /* '\n' is sent as CRLF */

/* Console output lock (M7): one writer at a time across klog and
 * user write(1/2), so concurrent processes cannot interleave
 * bytes and split markers/prompts. IRQ-off spinlock, re-entrant
 * for nested kernel prints; holder is never preempted. */
void serial_lock(void);
void serial_unlock(void);

/* Enable FIFO + RX interrupt. Call after PIC remap; the caller
 * registers serial_irq_handler on IRQ4 and unmasks it. */
void serial_rx_enable(void);
void serial_irq_handler(void *regs); /* drains UART into the ring */

/* Pop one received byte, or -1 when the ring is empty. Caller
 * serializes against the IRQ (cli) when it also sleeps on empty. */
int serial_rx_getc(void);
int serial_rx_available(void);

#endif
