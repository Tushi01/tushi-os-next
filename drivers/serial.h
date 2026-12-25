/* COM1 serial console driver (16550 UART, 115200 8N1).
 * The kernel's primary log sink and the automated tests' oracle. */
#ifndef TUSHI_DRIVERS_SERIAL_H
#define TUSHI_DRIVERS_SERIAL_H

void serial_init(void);
void serial_putc(char c);
void serial_puts(const char *s); /* '\n' is sent as CRLF */

#endif
