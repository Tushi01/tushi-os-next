/* Structured logging, panic and exception dump (M2). See log.h. */
#include <stdarg.h>
#include <stddef.h>
#include "log.h"
#include "serial.h"
#include "hal.h"
#include "fb.h"

/* Framebuffer state owned by kernel/main.c (pixels pointer is updated
 * when the kernel switches to its own page tables). */
extern framebuffer g_fb;
extern int g_fb_ok;

static void put_u64(uint64_t v)
{
    char buf[20];
    int i = 0;
    if (v == 0) { serial_putc('0'); return; }
    while (v) { buf[i++] = (char)('0' + v % 10); v /= 10; }
    while (i) serial_putc(buf[--i]);
}

static void put_hex64(uint64_t v)
{
    serial_puts("0x");
    int started = 0;
    for (int s = 60; s >= 0; s -= 4) {
        int d = (int)((v >> s) & 0xf);
        if (d || started || s == 0) {
            serial_putc((char)(d < 10 ? '0' + d : 'a' + d - 10));
            started = 1;
        }
    }
}

void klog(enum log_level level, const char *subsys, const char *fmt, ...)
{
    /* No static pointer table: early boot runs at the physical alias
     * where absolute (higher-half) pointers are not yet mapped. */
    serial_lock();
    const char *name = level == LOG_ERROR ? "ERROR"
                       : level == LOG_WARN ? "WARN"
                       : level == LOG_DEBUG ? "DEBUG" : "INFO";
    serial_putc('[');
    serial_puts(name);
    serial_puts("][");
    serial_puts(subsys);
    serial_puts("] ");
    va_list ap;
    va_start(ap, fmt);
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') { serial_putc(*p); continue; }
        p++;
        switch (*p) {
        case 's': serial_puts(va_arg(ap, const char *)); break;
        case 'c': serial_putc((char)va_arg(ap, int)); break;
        case 'u': put_u64(va_arg(ap, uint64_t)); break;
        case 'd': {
            int64_t v = va_arg(ap, int64_t);
            if (v < 0) { serial_putc('-'); put_u64((uint64_t)-v); }
            else put_u64((uint64_t)v);
            break;
        }
        case 'x': put_hex64(va_arg(ap, uint64_t)); break;
        case 'p': put_hex64((uint64_t)(uintptr_t)va_arg(ap, void *)); break;
        case '%': serial_putc('%'); break;
        default: serial_putc('%'); if (*p) serial_putc(*p); break;
        }
        if (!*p) break;
    }
    va_end(ap);
    serial_putc('\n');
    serial_unlock();
}

_Noreturn void halt_forever(void)
{
    for (;;)
        __asm__ volatile("cli; hlt");
}

static void panic_screen(const char *msg)
{
    if (!g_fb_ok) return;
    fb_gradient(&g_fb, 0x3a0a12, 0x12040a);
    fb_draw_text(&g_fb, 40, 40, "TUSHI OS NEXT - KERNEL PANIC", 0xffffff, 3);
    fb_draw_text(&g_fb, 40, 90, msg, 0xffb3ba, 2);
}

static volatile int g_panicking;

_Noreturn void panic(const char *msg)
{
    hal_cli();
    if (g_panicking)
        halt_forever(); /* fault inside panic: stop, do not recurse */
    g_panicking = 1;
    klog(LOG_ERROR, "kernel", "PANIC: %s", msg);
    serial_puts("TUSHI-NEXT-PANIC\n");
    panic_screen(msg);
    halt_forever();
}

static const char *exception_name(uint64_t v)
{
    switch (v) {
    case 0: return "#DE divide error";
    case 1: return "#DB debug";
    case 2: return "NMI";
    case 3: return "#BP breakpoint";
    case 4: return "#OF overflow";
    case 5: return "#BR bound range";
    case 6: return "#UD invalid opcode";
    case 7: return "#NM device not available";
    case 8: return "#DF double fault";
    case 10: return "#TS invalid TSS";
    case 11: return "#NP segment not present";
    case 12: return "#SS stack fault";
    case 13: return "#GP general protection";
    case 14: return "#PF page fault";
    case 16: return "#MF x87 FP";
    case 17: return "#AC alignment check";
    case 18: return "#MC machine check";
    case 19: return "#XM SIMD FP";
    case 20: return "#VE virtualization";
    case 21: return "#CP control protection";
    default: return "unknown exception";
    }
}

void klog_exception(regs_t *r, int fatal)
{
    klog(fatal ? LOG_ERROR : LOG_INFO, "cpu",
         "exception %u (%s) err=%x rip=%x cs=%x rflags=%x rsp=%x",
         r->int_no, exception_name(r->int_no), r->err_code, r->rip, r->cs,
         r->rflags, r->rsp);
    if (r->int_no == 14) {
        uint64_t cr2 = hal_read_cr2();
        klog(LOG_ERROR, "cpu",
             "page fault cr2=%x present=%u write=%u user=%u ifetch=%u",
             cr2, r->err_code & 1, (r->err_code >> 1) & 1,
             (r->err_code >> 2) & 1, (r->err_code >> 4) & 1);
        /* Deterministic marker for the induced-fault boot tests. */
        serial_puts("FAULT-CR2=");
        put_hex64(cr2);
        serial_puts("\nFAULT-ERR=");
        put_hex64(r->err_code);
        serial_puts("\n");
    }
    klog(LOG_ERROR, "cpu", "rax=%x rbx=%x rcx=%x rdx=%x", r->rax, r->rbx,
         r->rcx, r->rdx);
    klog(LOG_ERROR, "cpu", "rsi=%x rdi=%x rbp=%x r8=%x", r->rsi, r->rdi,
         r->rbp, r->r8);
    klog(LOG_ERROR, "cpu", "r9=%x r10=%x r11=%x r12=%x", r->r9, r->r10,
         r->r11, r->r12);
    klog(LOG_ERROR, "cpu", "r13=%x r14=%x r15=%x ss=%x", r->r13, r->r14,
         r->r15, r->ss);
}

_Noreturn void panic_exception(regs_t *r)
{
    hal_cli();
    if (g_panicking)
        halt_forever();
    g_panicking = 1;
    (void)r;
    serial_puts("TUSHI-NEXT-PANIC\n");
    panic_screen("CPU EXCEPTION - SEE SERIAL LOG");
    halt_forever();
}
