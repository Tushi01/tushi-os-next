/* interp-loadmin: PT_INTERP fixture whose PT_LOADs start at
 * vaddr 0x20000 (load_min != 0), built with -Ttext-segment.
 * The kernel must map it at ELF_INTERP_BIAS + vaddr and report
 * AT_BASE == ELF_INTERP_BIAS (the load bias), not
 * bias + load_min (review M13 M4). Nostdlib ET_DYN: reads the
 * auxv from the initial stack, prints a marker, exits 47 when
 * AT_BASE is exact, 48 when it is bias+load_min, 49 otherwise. */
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
    if (at_base == 0x30000000UL) {
        lx_write(1, ok_msg, sizeof(ok_msg) - 1);
        lx_sys6(LX_SYS_EXIT_GROUP, 47, 0, 0, 0, 0, 0);
    }
    lx_write(1, bad_msg, sizeof(bad_msg) - 1);
    lx_sys6(LX_SYS_EXIT_GROUP,
            at_base == 0x30020000UL ? 48 : 49, 0, 0, 0, 0, 0);
    for (;;)
        ;
}
