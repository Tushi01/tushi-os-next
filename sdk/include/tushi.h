/* Tushi OS NEXT native SDK (M5).
 *
 * Freestanding user-space library: no host libc, only the native
 * syscall ABI from <tushi/syscall.h>. Link a program with
 * sdk/crt0.S + sdk/libtushi.c using sdk/user.ld; the resulting ELF
 * carries a .note.tushi PT_NOTE (name "Tushi", type 1, desc = ABI
 * version) that the kernel loader uses to recognise native binaries.
 *
 * Entry contract (set up by crt0): main(argc, argv, envp) with a
 * SysV-style stack; environ and tushi_auxv are also exposed as
 * globals. Syscall wrappers return the raw kernel result: >= 0 on
 * success, -TUSHI_E* on error (see tushi_errstr).
 */
#ifndef TUSHI_SDK_H
#define TUSHI_SDK_H

#include <stdint.h>
#include <stddef.h>
#include "tushi/syscall.h"

#define TUSHI_ABI_VERSION 1u

/* Auxiliary vector entry types placed on the initial stack. */
#define TUSHI_AT_NULL   0u
#define TUSHI_AT_PHDR   3u
#define TUSHI_AT_PHENT  4u
#define TUSHI_AT_PHNUM  5u
#define TUSHI_AT_PAGESZ 6u
#define TUSHI_AT_ENTRY  9u
#define TUSHI_AT_UID    11u
#define TUSHI_AT_EUID   12u
#define TUSHI_AT_GID    13u
#define TUSHI_AT_EGID   14u
#define TUSHI_AT_RANDOM 25u

/* Standard descriptors: 0 = serial stdin (blocking read),
 * 1 = stdout, 2 = stderr; opened files start at 3. */
#define TUSHI_STDIN  0
#define TUSHI_STDOUT 1
#define TUSHI_STDERR 2

/* Set by crt0 before main runs. tushi_auxv points at the auxv
 * array of (type, value) uint64 pairs terminated by TUSHI_AT_NULL. */
extern char **environ;
extern uint64_t *tushi_auxv;

/* Look up an auxv entry; returns dflt when absent. */
uint64_t tushi_auxv_get(uint64_t type, uint64_t dflt);

/* Human-readable name for a negative syscall result, e.g.
 * tushi_errstr(-TUSHI_EACCES) -> "EACCES". Never NULL. */
const char *tushi_errstr(int64_t err);

/* ---- raw syscalls (rax = number, args rdi/rsi/rdx/r10) ---- */

static inline int64_t tushi_syscall0(uint64_t num)
{
    int64_t ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(num)
                     : "rcx", "r11", "memory");
    return ret;
}
static inline int64_t tushi_syscall1(uint64_t num, uint64_t a1)
{
    int64_t ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(num), "D"(a1)
                     : "rcx", "r11", "memory");
    return ret;
}
static inline int64_t tushi_syscall2(uint64_t num, uint64_t a1, uint64_t a2)
{
    int64_t ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(num), "D"(a1), "S"(a2)
                     : "rcx", "r11", "memory");
    return ret;
}
static inline int64_t tushi_syscall3(uint64_t num, uint64_t a1, uint64_t a2,
                                     uint64_t a3)
{
    int64_t ret;
    __asm__ volatile("syscall" : "=a"(ret)
                     : "a"(num), "D"(a1), "S"(a2), "d"(a3)
                     : "rcx", "r11", "memory");
    return ret;
}
static inline int64_t tushi_syscall4(uint64_t num, uint64_t a1, uint64_t a2,
                                     uint64_t a3, uint64_t a4)
{
    int64_t ret;
    register uint64_t r10 __asm__("r10") = a4;
    __asm__ volatile("syscall" : "=a"(ret)
                     : "a"(num), "D"(a1), "S"(a2), "d"(a3), "r"(r10)
                     : "rcx", "r11", "memory");
    return ret;
}

/* ---- process ---- */

_Noreturn void exit(int code);
int64_t getpid(void);
int64_t getuid(void);
int64_t getgid(void);
int64_t getcaps(void);        /* TUSHI_CAP_* mask (M11) */
int64_t setuid(uint64_t uid); /* root only; drop is irreversible */
int64_t setgid(uint64_t gid); /* root only */
void yield(void);
void sleep_ticks(uint64_t ticks); /* 100 ticks = 1 s */
int64_t ticks(void);              /* PIT ticks since boot */

/* Spawn a native program. argv is a NULL-terminated array with at
 * most TUSHI_SPAWN_ARGC_MAX entries whose total size fits the
 * TUSHI_SPAWN_BLOB_MAX blob; argv == NULL or argv[0] == NULL means
 * argv = { path }. Returns the child pid or -TUSHI_E*. */
int64_t spawn(const char *path, char *const argv[]);
/* Spawn with explicit child uid/gid/caps (M11). Only a root parent
 * may differ from its own uid/gid or grant capabilities; plain
 * spawn() inherits uid/gid and no capabilities. */
int64_t spawn_ex(const char *path, char *const argv[],
                 uint32_t uid, uint32_t gid, uint32_t caps);
/* Wait for pid; on success *status (if non-NULL) gets its exit code. */
int64_t wait(int64_t pid, int32_t *status);

/* ---- memory ---- */

/* Anonymous mapping, page-rounded by the kernel. prot is a mask of
 * TUSHI_PROT_*; WRITE|EXEC together is refused (W^X). NULL on error. */
void *mmap(uint64_t len, uint64_t prot);
int64_t munmap(void *addr, uint64_t len);

/* Simple allocator over mmap arenas (first-fit free list with
 * splitting and coalescing). free(NULL) is a no-op. Not thread-safe:
 * native processes are single-threaded in M5. */
void *malloc(size_t size);
void *calloc(size_t count, size_t size);
void *realloc(void *ptr, size_t size);
void free(void *ptr);

/* ---- files ---- */

/* flags: TUSHI_OPEN_CREATE/TRUNC/WRITE_ONLY/READ_ONLY. Neither
 * access bit means read+write (M4 compatibility). */
int64_t open(const char *path, uint64_t flags);
int64_t read(int64_t fd, void *buf, uint64_t len);
int64_t write(int64_t fd, const void *buf, uint64_t len);
int64_t close(int64_t fd);
int64_t seek(int64_t fd, int64_t offset, int whence); /* TUSHI_SEEK_* */
int64_t stat(const char *path, tushi_stat_t *out);
/* Writes "name\n" lines ("name/\n" for directories) into buf;
 * returns the number of bytes written (truncated at len). */
int64_t listdir(const char *path, char *buf, uint64_t len);
int64_t chmod(const char *path, uint64_t perms);
int64_t mkdir(const char *path);
int64_t unlink(const char *path);

/* ---- display / input / shm (M7) ---- */
int64_t fb_claim(tushi_fb_info_t *out); /* CAP_DISPLAY only (M11) */
int64_t fb_owner(void);                 /* display server pid or 0 */
int64_t input_read(tushi_input_event_t *out, uint64_t timeout_ticks);
int64_t shm_create(uint64_t len, tushi_shm_info_t *out);
int64_t shm_map(int64_t id, tushi_shm_info_t *out);
int64_t shm_map_for(int64_t id, int64_t owner_pid, tushi_shm_info_t *out);
int64_t shm_unmap(void *addr);
int64_t proc_list(tushi_proc_info_t *buf, uint64_t max);
int64_t time_now(tushi_time_t *out);    /* RTC + ticks */
int64_t sysinfo(tushi_sysinfo_t *out);
int64_t hwinfo(tushi_hwinfo_t *out);
int64_t ipc_trysend(int64_t pid, const void *buf, uint64_t len);
int64_t ipc_recv_timeout(tushi_ipc_msg_t *msg, uint64_t timeout_ticks);
int64_t wait_nohang(int64_t pid, int32_t *status);

/* ---- network / raw disk (M9/M10) ---- */
int64_t net_info(tushi_net_info_t *out);
int64_t net_ping(uint32_t ipv4_host_order);
int64_t disk_info(uint64_t index, tushi_disk_info_t *out);
/* uid 0 or CAP_DISK; sectors <= TUSHI_DISK_MAX_SECTORS per call. */
int64_t disk_read(uint64_t index, uint64_t lba, void *buf,
                  uint64_t sectors);
int64_t disk_write(uint64_t index, uint64_t lba, const void *buf,
                   uint64_t sectors);

/* ---- IPC (M3 mailbox, kept for completeness) ---- */

int64_t ipc_send(int64_t pid, const void *buf, uint64_t len);
int64_t ipc_recv(tushi_ipc_msg_t *msg); /* returns sender pid */

/* ---- strings / memory (also satisfy compiler-emitted calls) ---- */

size_t strlen(const char *s);
char *strcpy(char *dst, const char *src);
char *strcat(char *dst, const char *src);
char *strncpy(char *dst, const char *src, size_t n);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);

/* Value of environment variable name, or NULL. */
const char *getenv(const char *name);

/* ---- output ---- */

/* Minimal printf to stdout: %s %d %i %u %x %X %c %p %% with
 * optional l/ll/z length modifiers. No width/precision/floats.
 * Returns characters written or a negative syscall error. */
int printf(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));
int puts(const char *s);   /* s plus '\n' to stdout */
int putchar(int c);

#endif /* TUSHI_SDK_H */
