/* linux-dynamic: ET_DYN app with PT_INTERP=/lib/ld-tushi.so.1
 * linked against libtushilinux.so.1. Proves PLT/JUMP_SLOT,
 * GLOB_DAT data access and an R_X86_64_64 function pointer.
 * Exit 12 on success. */
#include "linux_sys.h"

extern int tushi_counter;
int tushi_add(int a, int b);
int tushi_bump(void);
const char *tushi_msg(void);

static int (*g_add_ptr)(int, int) = tushi_add;

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void put(const char *s) { lx_write(1, s, (lx_ulong)slen(s)); }
static int seq(const char *a, const char *b)
{
    int i = 0;
    while (a[i] && a[i] == b[i]) i++;
    return a[i] == b[i];
}

void _start(void)
{
    if (tushi_add(20, 22) != 42)
        lx_exit_group(3);
    if (g_add_ptr(1, 2) != 3)
        lx_exit_group(4);
    if (tushi_counter != 100)
        lx_exit_group(5);
    if (tushi_bump() != 101 || tushi_counter != 101)
        lx_exit_group(6);
    if (!seq(tushi_msg(), "libtushilinux"))
        lx_exit_group(7);
    put("LINUX-DYNAMIC-OK\n");
    lx_exit_group(12);
}
