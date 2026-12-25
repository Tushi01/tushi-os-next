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

void serial_putc(char c)
{
    /* Bounded wait: a missing/dead UART must not hang the kernel. */
    for (int i = 0; i < 100000 && (hal_inb(COM1 + 5) & 0x20) == 0; i++) { }
    hal_outb(COM1, (uint8_t)c);
}

void serial_puts(const char *s)
{
    while (*s) {
        if (*s == '\n') serial_putc('\r');
        serial_putc(*s++);
    }
}
