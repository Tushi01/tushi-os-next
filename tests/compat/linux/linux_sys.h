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
#define LX_EAFNOSUPPORT 97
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


/* ---- M11 fase 5: pipes, signals, fork/clone, futex, dirs ---- */
#define LX_SYS_OPEN 2
#define LX_SYS_STAT 4
#define LX_SYS_FSTAT 5
#define LX_SYS_LSTAT 6
#define LX_SYS_POLL 7
#define LX_SYS_LSEEK 8
#define LX_SYS_MPROTECT 10
#define LX_SYS_RT_SIGACTION 13
#define LX_SYS_RT_SIGPROCMASK 14
#define LX_SYS_RT_SIGRETURN 15
#define LX_SYS_IOCTL 16
#define LX_SYS_PREAD64 17
#define LX_SYS_PWRITE64 18
#define LX_SYS_ACCESS 21
#define LX_SYS_PIPE 22
#define LX_SYS_SELECT 23
#define LX_SYS_DUP 32
#define LX_SYS_DUP2 33
#define LX_SYS_PAUSE 34
#define LX_SYS_NANOSLEEP 35
#define LX_SYS_ALARM 37
#define LX_SYS_SOCKET 41
#define LX_SYS_CLONE 56
#define LX_SYS_FORK 57
#define LX_SYS_VFORK 58
#define LX_SYS_EXECVE 59
#define LX_SYS_EXIT 60
#define LX_SYS_WAIT4 61
#define LX_SYS_KILL 62
#define LX_SYS_FCNTL 72
#define LX_SYS_GETCWD 79
#define LX_SYS_CHDIR 80
#define LX_SYS_MKDIR 83
#define LX_SYS_RMDIR 84
#define LX_SYS_UNLINK 87
#define LX_SYS_GETUID 102
#define LX_SYS_GETGID 104
#define LX_SYS_SETUID 105
#define LX_SYS_SETGID 106
#define LX_SYS_GETPPID 110
#define LX_SYS_RT_SIGPENDING 127
#define LX_SYS_RT_SIGSUSPEND 130
#define LX_SYS_ARCH_PRCTL 158
#define LX_SYS_GETTID 186
#define LX_SYS_TKILL 200
#define LX_SYS_FUTEX 202
#define LX_SYS_GETDENTS64 217
#define LX_SYS_SET_TID_ADDRESS 218
#define LX_SYS_TGKILL 234
#define LX_SYS_PIPE2 293
#define LX_SYS_DUP3 292
#define LX_SYS_PPOLL 271
#define LX_SYS_NEWFSTATAT 262

#define LX_O_RDWR 2
#define LX_O_APPEND 02000
#define LX_O_NONBLOCK 04000
#define LX_O_CLOEXEC 02000000
#define LX_O_DIRECTORY 0200000
#define LX_O_EXCL 0200
#define LX_PROT_EXEC 4
#define LX_PROT_NONE 0
#define LX_MAP_SHARED 0x01
#define LX_MAP_FIXED 0x10
#define LX_SEEK_SET 0
#define LX_SEEK_CUR 1
#define LX_SEEK_END 2
#define LX_POLLIN 0x1
#define LX_POLLOUT 0x4
#define LX_POLLERR 0x8
#define LX_POLLHUP 0x10
#define LX_F_DUPFD 0
#define LX_F_GETFD 1
#define LX_F_SETFD 2
#define LX_F_GETFL 3
#define LX_F_SETFL 4
#define LX_FD_CLOEXEC 1
#define LX_TIOCGWINSZ 0x5413
#define LX_FIONREAD 0x541b

#define LX_SIGHUP 1
#define LX_SIGINT 2
#define LX_SIGQUIT 3
#define LX_SIGILL 4
#define LX_SIGTRAP 5
#define LX_SIGABRT 6
#define LX_SIGBUS 7
#define LX_SIGFPE 8
#define LX_SIGKILL 9
#define LX_SIGUSR1 10
#define LX_SIGSEGV 11
#define LX_SIGUSR2 12
#define LX_SIGPIPE 13
#define LX_SIGALRM 14
#define LX_SIGTERM 15
#define LX_SIGCHLD 17
#define LX_SIGCONT 18
#define LX_SIGSTOP 19
#define LX_SIGTSTP 20
#define LX_SIG_BLOCK 0
#define LX_SIG_UNBLOCK 1
#define LX_SIG_SETMASK 2
#define LX_SA_RESTORER 0x04000000UL
#define LX_SA_SIGINFO 0x4UL
#define LX_SIG_DFL ((void *)0)
#define LX_SIG_IGN ((void *)1)

#define LX_CLONE_VM 0x00000100UL
#define LX_CLONE_FS 0x00000200UL
#define LX_CLONE_FILES 0x00000400UL
#define LX_CLONE_SIGHAND 0x00000800UL
#define LX_CLONE_THREAD 0x00010000UL
#define LX_CLONE_SETTLS 0x00080000UL
#define LX_CLONE_PARENT_SETTID 0x00100000UL
#define LX_CLONE_CHILD_CLEARTID 0x00200000UL
#define LX_CLONE_CHILD_SETTID 0x01000000UL
#define LX_ARCH_SET_FS 0x1002
#define LX_FUTEX_WAIT 0
#define LX_FUTEX_WAKE 1
#define LX_FUTEX_PRIVATE 128

#define LX_EAGAIN 11
#define LX_EFAULT 14
#define LX_EINVAL 22
#define LX_EPIPE 32
#define LX_ESPIPE 29
#define LX_ENOTTY 25
#define LX_ECHILD 10

struct lx_sigaction {
    void *handler;
    unsigned long flags;
    void *restorer;
    unsigned long mask[2];
};
struct lx_pollfd { int fd; short events; short revents; };
struct lx_timespec { long tv_sec; long tv_nsec; };
struct lx_stat {
    unsigned long st_dev, st_ino, st_nlink;
    unsigned int st_mode, st_uid, st_gid, __pad0;
    unsigned long st_rdev;
    long st_size, st_blksize, st_blocks;
    long atime, atime_nsec, mtime, mtime_nsec, ctime, ctime_nsec;
    long __unused[3];
};

static inline lx_long lx3(lx_long n, lx_long a, lx_long b, lx_long c)
{ return lx_sys6(n, a, b, c, 0, 0, 0); }

#endif /* LINUX_SYS_H */

/* ---- M12 Linux Foundation ---- */
#define LX_SYS_RENAME 82
#define LX_SYS_TRUNCATE 76
#define LX_SYS_FTRUNCATE 77
#define LX_SYS_FSYNC 74
#define LX_SYS_FDATASYNC 75
#define LX_SYS_UMASK 95
#define LX_SYS_READLINK 89
#define LX_SYS_SYMLINK 88
#define LX_SYS_CHMOD 90
#define LX_SYS_FCHMOD 91
#define LX_SYS_CHOWN 92
#define LX_SYS_MADVISE 28
#define LX_SYS_MREMAP 25
#define LX_SYS_GETGROUPS 115
#define LX_SYS_PRCTL 157
#define LX_SYS_WAITID 247
#define LX_SYS_MKDIRAT 258
#define LX_SYS_RENAMEAT 264
#define LX_SYS_READLINKAT 267
#define LX_SYS_FCHMODAT 268
#define LX_SYS_UNLINKAT 263
#define LX_SYS_FACCESSAT 269
#define LX_SYS_RENAMEAT2 316
#define LX_SYS_STATX 332
#define LX_SYS_FACCESSAT2 439
#define LX_SYS_PRLIMIT64 302
#define LX_SYS_FCHDIR 81
#define LX_SYS_GETRUSAGE 98
#define LX_AT_REMOVEDIR 0x200
#define LX_AT_EMPTY_PATH 0x1000
#define LX_MADV_DONTNEED 4
#define LX_MREMAP_MAYMOVE 1
#define LX_EPERM 1
#define LX_ENOENT 2
#define LX_ESRCH 3
#define LX_EBADF 9
#define LX_EACCES 13
#define LX_EEXIST 17
#define LX_ENOTDIR 20
#define LX_EISDIR 21
#define LX_ENOEXEC 8
#define LX_ARCH_SET_GS 0x1001
#define LX_ARCH_GET_GS 0x1004
#define LX_ARCH_GET_FS 0x1003
