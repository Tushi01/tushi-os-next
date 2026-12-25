/* linux_hello: a real static, nostdlib Linux x86-64 binary used to
 * prove the Tushi OS NEXT Linux compat layer (M6). It talks to the
 * kernel ONLY through raw Linux syscalls (see linux_sys.h): no
 * libc, no PT_INTERP, no Tushi note, so the loader must classify it
 * as a foreign Linux ELF.
 *
 * Contract with the kernel under test:
 *  - initial stack is SysV: argc, argv[], NULL, envp[], NULL, auxv
 *    with AT_PAGESZ = 4096;
 *  - /etc/motd exists and is readable;
 *  - the filesystem is writable (creates /home/linux-out.txt);
 *  - uname sysname is "TushiOS";
 *  - unknown syscall numbers return -ENOSYS.
 *
 * Prints LINUX-* markers on stdout and exits via exit_group(7) on
 * success; any failure prints LINUX-FAIL-<what> and exits with 1.
 *
 * Build (from repo root):
 *   clang -target x86_64-unknown-linux-gnu -ffreestanding -fno-builtin \
 *     -fno-stack-protector -fno-pic -mno-red-zone -Wall -Wextra -Werror \
 *     -nostdlib -static -c tests/compat/linux/linux_hello.c -o /tmp/lh.o
 *   ld.lld --build-id=none -z noexecstack \
 *     -T tests/compat/linux/linux.ld /tmp/lh.o -o /tmp/linux_hello
 */
#include "linux_sys.h"

#define AT_NULL   0
#define AT_PAGESZ 6

static char io_buf[256];
static char uts_buf[6 * 65]; /* struct utsname: 6 fields of 65 */
static lx_long ts_buf[2];    /* struct timespec: sec, nsec */

static lx_ulong slen(const char *s)
{
    lx_ulong n = 0;
    while (s[n])
        n++;
    return n;
}

static int write_all(const char *s)
{
    lx_ulong len = slen(s), done = 0;
    while (done < len) {
        lx_long r = lx_write(1, s + done, len - done);
        if (r == -LX_EINTR)
            continue;
        if (r <= 0)
            return -1;
        done += (lx_ulong)r;
    }
    return 0;
}

__attribute__((noreturn)) static void fail(const char *what)
{
    write_all("LINUX-FAIL-");
    write_all(what);
    write_all("\n");
    lx_exit_group(1);
}

static void ok(const char *line)
{
    if (write_all(line) != 0)
        lx_exit_group(1); /* cannot even report: bail out */
}

/* Read exactly len bytes (or fail). Returns 0 on success. */
static int read_exact(lx_long fd, char *buf, lx_ulong len)
{
    lx_ulong done = 0;
    while (done < len) {
        lx_long r = lx_read(fd, buf + done, len - done);
        if (r == -LX_EINTR)
            continue;
        if (r <= 0)
            return -1;
        done += (lx_ulong)r;
    }
    return 0;
}

static int streq(const char *a, const char *b)
{
    lx_ulong i = 0;
    while (a[i] && b[i]) {
        if (a[i] != b[i])
            return 0;
        i++;
    }
    return a[i] == b[i];
}

int linux_main(lx_long *sp)
{
    lx_long fd, r;
    lx_long argc = sp[0];
    lx_long *p;
    int pagesz_ok = 0;

    ok("LINUX-HELLO\n");

    /* --- initial stack: argc, argv, envp, auxv --- */
    if (argc < 1 || argc > 1024)
        fail("auxv");
    p = sp + 1 + argc;      /* &argv[argc] == NULL slot */
    if (*p != 0)
        fail("auxv");
    p++;                    /* envp[0] */
    while (*p != 0)
        p++;
    p++;                    /* auxv[0].a_type */
    for (; p[0] != AT_NULL; p += 2) {
        if (p[0] == AT_PAGESZ && p[1] == 4096)
            pagesz_ok = 1;
    }
    if (!pagesz_ok)
        fail("auxv");
    ok("LINUX-AUXV-OK\n");

    /* --- files: read /etc/motd, write + verify /home/linux-out.txt --- */
    fd = lx_openat(LX_AT_FDCWD, "/etc/motd", LX_O_RDONLY, 0);
    if (fd < 0)
        fail("motd-open");
    r = lx_read(fd, io_buf, sizeof(io_buf));
    if (r <= 0)
        fail("motd-read");
    if (lx_close(fd) != 0)
        fail("motd-close");

    fd = lx_openat(LX_AT_FDCWD, "/home/linux-out.txt",
                   LX_O_CREAT | LX_O_WRONLY | LX_O_TRUNC, 0644);
    if (fd < 0)
        fail("out-open");
    {
        const char *msg = "linux-was-here\n";
        lx_ulong len = slen(msg), done = 0;
        while (done < len) {
            r = lx_write(fd, msg + done, len - done);
            if (r == -LX_EINTR)
                continue;
            if (r <= 0)
                fail("out-write");
            done += (lx_ulong)r;
        }
    }
    if (lx_close(fd) != 0)
        fail("out-close");

    fd = lx_openat(LX_AT_FDCWD, "/home/linux-out.txt", LX_O_RDONLY, 0);
    if (fd < 0)
        fail("out-reopen");
    if (read_exact(fd, io_buf, 15) != 0)
        fail("out-read");
    io_buf[15] = '\0';
    if (!streq(io_buf, "linux-was-here\n"))
        fail("out-content");
    if (lx_close(fd) != 0)
        fail("out-close2");
    ok("LINUX-FILE-OK\n");

    /* --- brk: grow by 8192, pattern-check, shrink back --- */
    {
        lx_long cur = lx_brk(0);
        lx_long grown;
        volatile unsigned char *mem;
        if (cur == 0 || (cur < 0 && cur >= -4095))
            fail("brk-query");
        grown = lx_brk((void *)(cur + 8192));
        if (grown != cur + 8192)
            fail("brk-grow");
        mem = (volatile unsigned char *)cur;
        mem[0] = 0xA5;
        mem[4095] = 0x5A;
        mem[8191] = 0xC3;
        if (mem[0] != 0xA5 || mem[4095] != 0x5A || mem[8191] != 0xC3)
            fail("brk-pattern");
        if (lx_brk((void *)cur) != cur)
            fail("brk-shrink");
    }
    ok("LINUX-BRK-OK\n");

    /* --- mmap anonymous RW, pattern-check, munmap --- */
    {
        lx_long addr = lx_mmap(0, 8192, LX_PROT_READ | LX_PROT_WRITE,
                               LX_MAP_PRIVATE | LX_MAP_ANONYMOUS, -1, 0);
        volatile unsigned char *mem;
        if (addr == 0 || (addr < 0 && addr >= -4095))
            fail("mmap");
        mem = (volatile unsigned char *)addr;
        mem[0] = 0x11;
        mem[4096] = 0x22;
        mem[8191] = 0x33;
        if (mem[0] != 0x11 || mem[4096] != 0x22 || mem[8191] != 0x33)
            fail("mmap-pattern");
        if (lx_munmap((void *)addr, 8192) != 0)
            fail("munmap");
    }
    ok("LINUX-MMAP-OK\n");

    /* --- clock_gettime(CLOCK_MONOTONIC): plausible + monotonic --- */
    {
        lx_long sec1, nsec1;
        if (lx_clock_gettime(LX_CLOCK_MONOTONIC, ts_buf) != 0)
            fail("clock");
        sec1 = ts_buf[0];
        nsec1 = ts_buf[1];
        if (sec1 < 0 || sec1 > 4102444800L /* year 2100 */ ||
            nsec1 < 0 || nsec1 > 999999999L)
            fail("clock-range");
        if (lx_clock_gettime(LX_CLOCK_MONOTONIC, ts_buf) != 0)
            fail("clock2");
        if (ts_buf[0] < sec1 ||
            (ts_buf[0] == sec1 && ts_buf[1] < nsec1))
            fail("clock-monotonic");
    }

    /* --- uname: sysname must be exactly "TushiOS" --- */
    if (lx_uname(uts_buf) != 0)
        fail("uname");
    uts_buf[64] = '\0'; /* stay inside the sysname field */
    if (!streq(uts_buf, "TushiOS"))
        fail("uname-sysname");

    /* --- getpid --- */
    if (lx_getpid() <= 0)
        fail("getpid");

    /* --- getrandom: 16 bytes, not all zero --- */
    {
        unsigned char rnd[16];
        lx_ulong done = 0;
        int nonzero = 0, i;
        while (done < sizeof(rnd)) {
            r = lx_getrandom(rnd + done, sizeof(rnd) - done, 0);
            if (r == -LX_EINTR)
                continue;
            if (r <= 0)
                fail("getrandom");
            done += (lx_ulong)r;
        }
        for (i = 0; i < 16; i++)
            if (rnd[i] != 0)
                nonzero = 1;
        if (!nonzero)
            fail("getrandom-zero");
    }

    /* --- unknown syscall must be an honest -ENOSYS --- */
    r = lx_sys6(999, 0, 0, 0, 0, 0, 0);
    if (r != -LX_ENOSYS)
        fail("enosys");
    ok("LINUX-ENOSYS-OK\n");

    ok("LINUX-APP-OK\n");
    lx_exit_group(7);
}

/* Process entry: rsp points at argc. Save it, force 16-byte stack
 * alignment for the C call, clear rbp (end of frame chain). */
__attribute__((naked)) void _start(void)
{
    __asm__ volatile(
        "mov %%rsp, %%rdi\n"
        "xor %%rbp, %%rbp\n"
        "and $-16, %%rsp\n"
        "call linux_main\n"
        "mov %%eax, %%edi\n" /* only reached if exit_group returned */
        "mov $231, %%eax\n"
        "syscall\n"
        "hlt\n"
        ::: "memory");
}
