/* Tushi OS NEXT native syscall ABI (ADR-007).
 *
 * Entry: SYSCALL instruction. rax = number, args in rdi, rsi, rdx,
 * r10, r8, r9 (Linux-like register assignment so the future Linux
 * compat layer is a thin translation). Return in rax: >= 0 success,
 * negative TUSHI_E* error. rcx (return RIP) and r11 (RFLAGS) are
 * clobbered by the CPU; every other register is preserved.
 *
 * Pointers are user virtual addresses, validated and copied by the
 * kernel (copy_from_user/copy_to_user); a bad pointer is an error,
 * never a kernel fault. Maximum single transfer: 64 KiB.
 */
#ifndef TUSHI_SYSCALL_H
#define TUSHI_SYSCALL_H

#include <stdint.h>

#define TUSHI_SYS_WRITE   0 /* (fd, buf, len) -> bytes written */
#define TUSHI_SYS_EXIT    1 /* (code) -> noreturn */
#define TUSHI_SYS_GETPID  2 /* () -> pid */
#define TUSHI_SYS_YIELD   3 /* () -> 0 */
#define TUSHI_SYS_SLEEP   4 /* (ticks) -> 0; 100 ticks = 1 s */
#define TUSHI_SYS_IPC_SEND 5 /* (pid, buf, len<=56) -> 0, blocks if full */
#define TUSHI_SYS_IPC_RECV 6 /* (buf64) -> sender pid, blocks if empty */
#define TUSHI_SYS_OPEN    7 /* (path, flags) -> fd (M4) */
#define TUSHI_SYS_READ    8 /* (fd, buf, len) -> bytes read (M4) */
#define TUSHI_SYS_CLOSE   9 /* (fd) -> 0 (M4) */
#define TUSHI_SYS_SEEK    10 /* (fd, offset, whence) -> new offset (M4) */
#define TUSHI_SYS_STAT    11 /* (path, buf) -> 0 (M4) */
#define TUSHI_SYS_LISTDIR 12 /* (path, buf, len) -> bytes (M4) */

#define TUSHI_EINVAL 1
#define TUSHI_EFAULT 2
#define TUSHI_ENOSYS 3
#define TUSHI_ESRCH  4
#define TUSHI_ENOENT 5
#define TUSHI_EEXIST 6
#define TUSHI_ENOSPC 7
#define TUSHI_EBADF  8
#define TUSHI_EISDIR 9
#define TUSHI_ENOTDIR 10
#define TUSHI_EIO    11
#define TUSHI_ENOMEM 12
#define TUSHI_ENOTEMPTY 13
#define TUSHI_EROFS  14

#define TUSHI_IPC_DATA_MAX 56
#define TUSHI_IPC_MSG_SIZE 64
/* IPC message as copied to user by IPC_RECV. */
typedef struct {
    int64_t sender;
    uint64_t len;
    uint8_t data[TUSHI_IPC_DATA_MAX];
} tushi_ipc_msg_t;

#define TUSHI_OPEN_CREATE 1
#define TUSHI_OPEN_TRUNC  2
#define TUSHI_SEEK_SET 0
#define TUSHI_SEEK_CUR 1
#define TUSHI_SEEK_END 2

typedef struct {
    uint64_t size;
    uint64_t inode;
    uint32_t is_dir;
    uint32_t perms;
} tushi_stat_t;

#define TUSHI_USER_LIMIT 0x0000800000000000ULL
#define TUSHI_SYSCALL_MAX_TRANSFER 65536ULL

/* Pure range check (host-testable): [addr, addr+len) must lie fully
 * in canonical user space without wrapping. len 0 is always valid. */
static inline int tushi_user_range_ok(uint64_t addr, uint64_t len)
{
    if (len == 0)
        return 1;
    if (addr >= TUSHI_USER_LIMIT)
        return 0;
    if (len > TUSHI_USER_LIMIT - addr)
        return 0;
    return 1;
}

#endif /* TUSHI_SYSCALL_H */
