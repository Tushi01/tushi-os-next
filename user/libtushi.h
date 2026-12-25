/* Minimal user-space syscall wrappers (M3). The real SDK is M5;
 * this is the smallest honest libc-shaped surface for test programs. */
#ifndef TUSHI_USER_LIBTUSHI_H
#define TUSHI_USER_LIBTUSHI_H

#include <stdint.h>
#include <stddef.h>
#include "tushi/syscall.h"

static inline int64_t sys3(uint64_t num, uint64_t a1, uint64_t a2,
                           uint64_t a3)
{
    int64_t ret;
    register uint64_t r10 __asm__("r10") = 0;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(num), "D"(a1), "S"(a2), "d"(a3), "r"(r10)
                     : "rcx", "r11", "memory");
    return ret;
}

static inline uint64_t ustrlen(const char *s)
{
    uint64_t n = 0;
    while (s[n])
        n++;
    return n;
}

static inline int64_t u_write(const char *s)
{
    return sys3(TUSHI_SYS_WRITE, 1, (uint64_t)(uintptr_t)s, ustrlen(s));
}
static inline _Noreturn void u_exit(int code)
{
    sys3(TUSHI_SYS_EXIT, (uint64_t)(int64_t)code, 0, 0);
    __builtin_unreachable();
}
static inline int64_t u_getpid(void) { return sys3(TUSHI_SYS_GETPID, 0, 0, 0); }
static inline void u_yield(void) { sys3(TUSHI_SYS_YIELD, 0, 0, 0); }
static inline void u_sleep(uint64_t ticks) { sys3(TUSHI_SYS_SLEEP, ticks, 0, 0); }
static inline int64_t u_ipc_send(int64_t pid, const void *buf, uint64_t len)
{
    return sys3(TUSHI_SYS_IPC_SEND, (uint64_t)pid,
                (uint64_t)(uintptr_t)buf, len);
}
static inline int64_t u_ipc_recv(tushi_ipc_msg_t *msg)
{
    return sys3(TUSHI_SYS_IPC_RECV, (uint64_t)(uintptr_t)msg, 0, 0);
}

#endif
