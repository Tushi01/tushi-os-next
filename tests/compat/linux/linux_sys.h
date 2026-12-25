/* Raw Linux x86-64 syscall wrappers for the compat test app.
 * No libc: numbers and register convention from the public Linux
 * x86-64 syscall ABI (rax = number, args rdi/rsi/rdx/r10/r8/r9,
 * rcx and r11 clobbered by the SYSCALL instruction, return in rax
 * as a value or a negative errno in [-4095, -1]). */
#ifndef LINUX_SYS_H
#define LINUX_SYS_H

typedef long lx_long;
typedef unsigned long lx_ulong;

#define LX_SYS_READ          0
#define LX_SYS_WRITE         1
#define LX_SYS_CLOSE         3
#define LX_SYS_MMAP          9
#define LX_SYS_MUNMAP        11
#define LX_SYS_BRK           12
#define LX_SYS_GETPID        39
#define LX_SYS_UNAME         63
#define LX_SYS_CLOCK_GETTIME 228
#define LX_SYS_EXIT_GROUP    231
#define LX_SYS_OPENAT        257
#define LX_SYS_GETRANDOM     318

#define LX_AT_FDCWD   (-100)
#define LX_O_RDONLY   0
#define LX_O_WRONLY   1
#define LX_O_CREAT    0100
#define LX_O_TRUNC    01000
#define LX_PROT_READ  1
#define LX_PROT_WRITE 2
#define LX_MAP_PRIVATE   0x02
#define LX_MAP_ANONYMOUS 0x20
#define LX_CLOCK_MONOTONIC 1
#define LX_ENOSYS 38
#define LX_EINTR  4

static inline lx_long lx_sys6(lx_long n, lx_long a1, lx_long a2,
                              lx_long a3, lx_long a4, lx_long a5,
                              lx_long a6)
{
    register lx_long r10 __asm__("r10") = a4;
    register lx_long r8 __asm__("r8") = a5;
    register lx_long r9 __asm__("r9") = a6;
    lx_long ret;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(n), "D"(a1), "S"(a2), "d"(a3),
                       "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return ret;
}

static inline lx_long lx_write(lx_long fd, const void *buf, lx_ulong len)
{
    return lx_sys6(LX_SYS_WRITE, fd, (lx_long)buf, (lx_long)len, 0, 0, 0);
}

static inline lx_long lx_read(lx_long fd, void *buf, lx_ulong len)
{
    return lx_sys6(LX_SYS_READ, fd, (lx_long)buf, (lx_long)len, 0, 0, 0);
}

static inline lx_long lx_openat(lx_long dirfd, const char *path,
                                lx_long flags, lx_long mode)
{
    return lx_sys6(LX_SYS_OPENAT, dirfd, (lx_long)path, flags, mode, 0, 0);
}

static inline lx_long lx_close(lx_long fd)
{
    return lx_sys6(LX_SYS_CLOSE, fd, 0, 0, 0, 0, 0);
}

static inline lx_long lx_brk(void *addr)
{
    return lx_sys6(LX_SYS_BRK, (lx_long)addr, 0, 0, 0, 0, 0);
}

static inline lx_long lx_mmap(void *addr, lx_ulong len, lx_long prot,
                              lx_long flags, lx_long fd, lx_long off)
{
    return lx_sys6(LX_SYS_MMAP, (lx_long)addr, (lx_long)len, prot,
                   flags, fd, off);
}

static inline lx_long lx_munmap(void *addr, lx_ulong len)
{
    return lx_sys6(LX_SYS_MUNMAP, (lx_long)addr, (lx_long)len, 0, 0, 0, 0);
}

static inline lx_long lx_clock_gettime(lx_long clk, void *ts)
{
    return lx_sys6(LX_SYS_CLOCK_GETTIME, clk, (lx_long)ts, 0, 0, 0, 0);
}

static inline lx_long lx_uname(void *uts)
{
    return lx_sys6(LX_SYS_UNAME, (lx_long)uts, 0, 0, 0, 0, 0);
}

static inline lx_long lx_getpid(void)
{
    return lx_sys6(LX_SYS_GETPID, 0, 0, 0, 0, 0, 0);
}

static inline lx_long lx_getrandom(void *buf, lx_ulong len, lx_long flags)
{
    return lx_sys6(LX_SYS_GETRANDOM, (lx_long)buf, (lx_long)len, flags,
                   0, 0, 0);
}

__attribute__((noreturn)) static inline void lx_exit_group(lx_long code)
{
    lx_sys6(LX_SYS_EXIT_GROUP, code, 0, 0, 0, 0, 0);
    for (;;)
        __asm__ volatile("hlt");
}

#endif /* LINUX_SYS_H */
