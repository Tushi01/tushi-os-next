/* interp-loadmin: PT_INTERP fixture whose PT_LOADs start at
 * vaddr 0x20000 (load_min != 0), built with -Ttext-segment.
 * The kernel maps it at an ASLR bias in [0x30000000,
 * 0x50000000) + vaddr and must report AT_BASE == bias (the
 * load bias), not bias + load_min (review M13 M4). The
 * check is relative: own runtime address minus AT_BASE must
 * land in [0x20000, 0x30000) (this image's vaddr range);
 * bias+load_min would give a delta below 0x1000. Nostdlib
 * ET_DYN: reads the auxv from the initial stack, prints a
 * marker, exits 47 when AT_BASE is the bias, 49 otherwise. */
#include "linux_sys.h"

static const char ok_msg[] = "INTERP-LOADMIN-OK\n";
static const char bad_msg[] = "INTERP-LOADMIN-BADBASE\n";

__attribute__((noreturn)) void interp_start(unsigned long *sp);
__attribute__((naked, noreturn)) void _start(void)
{
    /* rsp must be captured before any prologue push. */
    __asm__ volatile("mov %rsp, %rdi\n\tjmp interp_start");
}

__attribute__((noreturn)) void interp_start(unsigned long *sp)
{
    unsigned long argc = sp[0];
    unsigned long *p = sp + 1 + argc + 1; /* envp */
    while (*p)
        p++;
    p++; /* auxv */
    unsigned long at_base = 0;
    for (; p[0] != 0; p += 2)
        if (p[0] == 7) /* AT_BASE */
            at_base = p[1];
    unsigned long self = (unsigned long)&interp_start;
    unsigned long delta = self - at_base;
    if (at_base >= 0x30000000UL && at_base < 0x50000000UL &&
        (at_base & 0xfffUL) == 0 && delta >= 0x20000UL &&
        delta < 0x30000UL) {
        lx_write(1, ok_msg, sizeof(ok_msg) - 1);
        lx_sys6(LX_SYS_EXIT_GROUP, 47, 0, 0, 0, 0, 0);
    }
    lx_write(1, bad_msg, sizeof(bad_msg) - 1);
    lx_sys6(LX_SYS_EXIT_GROUP, 49, 0, 0, 0, 0, 0);
    for (;;)
        ;
}
