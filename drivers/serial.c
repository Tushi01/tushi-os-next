#include "serial.h"
#include "hal.h"

#define COM1 0x3f8

void serial_init(void)
{
    hal_outb(COM1 + 1, 0x00); /* interrupts off (polled output) */
    hal_outb(COM1 + 3, 0x80); /* DLAB */
    hal_outb(COM1 + 0, 0x01); /* divisor 1 = 115200 */
    hal_outb(COM1 + 1, 0x00);
    hal_outb(COM1 + 3, 0x03); /* 8N1 */
    hal_outb(COM1 + 4, 0x03); /* DTR + RTS */
}

static volatile uint32_t g_out_locked;
static int g_out_depth;
static uint64_t g_out_flags;

void serial_lock(void)
{
    if (g_out_depth > 0) { /* nested print in the holder */
        g_out_depth++;
        return;
    }
    uint64_t flags = hal_read_rflags();
    hal_cli();
    while (__atomic_exchange_n(&g_out_locked, 1u, __ATOMIC_ACQUIRE))
        hal_pause();
    g_out_flags = flags;
    g_out_depth = 1;
}
void serial_unlock(void)
{
    if (--g_out_depth > 0)
        return;
    __atomic_store_n(&g_out_locked, 0u, __ATOMIC_RELEASE);
    if (g_out_flags & (1ULL << 9))
        hal_sti();
}

void serial_putc(char c)
{
    /* Wait for THRE before writing: writing into a full TX
     * FIFO drops the byte silently, which split test markers
     * under burst (Wayland WINDOW-OPEN, CI 51883857316) when
     * the host chardev stalled draining. The bound is only a
     * dead-UART escape (a missing UART usually reads 0xFF, so
     * THRE is already set); it must be far longer than any
     * host-side stall, and pause keeps the poll from starving
     * the emulator/host thread that drains the FIFO. */
    for (uint32_t i = 0; i < 1000000u
             && (hal_inb(COM1 + 5) & 0x20) == 0; i++)
        hal_pause();
    hal_outb(COM1, (uint8_t)c);
}

void serial_puts(const char *s)
{
    while (*s) {
        if (*s == '\n') serial_putc('\r');
        serial_putc(*s++);
    }
}

/* ---------------- receive ring (M5) ----------------
 * Single producer (IRQ4) / single consumer (stdin reader). Indices
 * are monotonic; the byte count is head-tail. Overflow drops the
 * newest byte and counts it: a flooded console must never corrupt
 * the ring or block the IRQ. */
#define RX_RING_SIZE 1024u
static volatile uint8_t g_rx_ring[RX_RING_SIZE];
static volatile uint32_t g_rx_head; /* written by IRQ */
static volatile uint32_t g_rx_tail; /* written by reader */
static volatile uint32_t g_rx_dropped;

void serial_rx_enable(void)
{
    hal_outb(COM1 + 2, 0xC7); /* FIFO on, clear RX/TX, 14-byte trig */
    hal_outb(COM1 + 4, 0x0B); /* DTR + RTS + OUT2 (IRQ gate) */
    hal_outb(COM1 + 1, 0x01); /* RX-data-available interrupt */
    (void)hal_inb(COM1);      /* drain any stale byte */
}

void serial_irq_handler(void *regs)
{
    (void)regs;
    /* Drain while data-ready. Reading IIR/LSR clears the source;
     * the dispatcher sends PIC EOI after we return. */
    for (int budget = 256; budget > 0 && (hal_inb(COM1 + 5) & 0x01);
         budget--) { /* bounded: RX flood cannot livelock IRQ */
        uint8_t c = hal_inb(COM1);
        if (g_rx_head - g_rx_tail >= RX_RING_SIZE) {
            g_rx_dropped++;
            continue;
        }
        g_rx_ring[g_rx_head % RX_RING_SIZE] = c;
        g_rx_head++;
    }
}

int serial_rx_available(void)
{
    return (int)(g_rx_head - g_rx_tail);
}

int serial_rx_getc(void)
{
    if (g_rx_head == g_rx_tail)
        return -1;
    uint8_t c = g_rx_ring[g_rx_tail % RX_RING_SIZE];
    g_rx_tail++;
    return c;
}
