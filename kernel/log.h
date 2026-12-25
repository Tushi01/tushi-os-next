/* Structured kernel logging + panic (M2).
 *
 * klog writes "[LEVEL][subsystem] message" to COM1. Supported format
 * specifiers: %s %c %u (uint64) %d (int64) %x (uint64 hex) %p %% .
 * Raw test markers are printed separately via serial_puts so their
 * exact text stays stable for the boot test. */
#ifndef TUSHI_KERNEL_LOG_H
#define TUSHI_KERNEL_LOG_H

#include <stdint.h>
#include "idt.h" /* regs_t */

enum log_level { LOG_ERROR = 0, LOG_WARN = 1, LOG_INFO = 2, LOG_DEBUG = 3 };

void klog(enum log_level level, const char *subsys, const char *fmt, ...);

/* Exception reporting, called from the IDT dispatcher (arch/x86_64). */
void klog_exception(regs_t *r, int fatal);
_Noreturn void panic_exception(regs_t *r);

_Noreturn void panic(const char *msg);
_Noreturn void halt_forever(void);

#endif
