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
#define TUSHI_SYS_SPAWN   13 /* (path, argv_blob, blob_len) -> pid (M5) */
#define TUSHI_SYS_WAIT    14 /* (pid, status_ptr) -> 0 (M5) */
#define TUSHI_SYS_MMAP    15 /* (len, prot) -> addr, anon (M5) */
#define TUSHI_SYS_MUNMAP  16 /* (addr, len) -> 0 (M5) */
#define TUSHI_SYS_TICKS   17 /* () -> PIT ticks since boot (M5) */
#define TUSHI_SYS_CHMOD   18 /* (path, perms) -> 0 (M5) */
#define TUSHI_SYS_MKDIR   19 /* (path) -> 0 (M5) */
#define TUSHI_SYS_UNLINK  20 /* (path) -> 0 (M5) */
#define TUSHI_SYS_GETUID  21 /* () -> uid (M5) */
#define TUSHI_SYS_SETUID  22 /* (uid) -> 0, root only (M5) */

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
#define TUSHI_EACCES 15
#define TUSHI_ENOEXEC 16
#define TUSHI_EPERM  17
#define TUSHI_ENOTTY 18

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
/* Access mode (M5): default (neither bit) is read+write for M4
 * compatibility; WRITE_ONLY needs only the write permission bit,
 * READ_ONLY only the read bit. Both bits together is EINVAL. */
#define TUSHI_OPEN_WRITE_ONLY 4
#define TUSHI_OPEN_READ_ONLY  8

/* mmap protection bits (M5). W+X together is refused (W^X). */
#define TUSHI_PROT_READ  1
#define TUSHI_PROT_WRITE 2
#define TUSHI_PROT_EXEC  4

/* Spawn argv blob (M5): NUL-separated strings, argv[0] first,
 * terminated by an empty string. Bounded so the kernel copies it
 * into a fixed buffer. Environment is inherited as a fixed minimal
 * set by the kernel in M5 (PATH=/bin, TERM=serial, HOME=/). */
#define TUSHI_SPAWN_BLOB_MAX 512
#define TUSHI_SPAWN_ARGC_MAX 8
#define TUSHI_SEEK_SET 0
#define TUSHI_SEEK_CUR 1
#define TUSHI_SEEK_END 2

typedef struct {
    uint64_t size;
    uint64_t inode;
    uint32_t is_dir;
    uint32_t perms;
    uint32_t owner_uid;
    uint32_t reserved;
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
