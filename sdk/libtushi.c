/* Tushi OS NEXT native SDK implementation (M5). Freestanding:
 * everything here is built on the raw syscalls in <tushi.h>. */
#include <stdarg.h>
#include "tushi.h"

/* ---- auxv / errors ---- */

uint64_t tushi_auxv_get(uint64_t type, uint64_t dflt)
{
    if (!tushi_auxv)
        return dflt;
    for (uint64_t *p = tushi_auxv; p[0] != TUSHI_AT_NULL; p += 2)
        if (p[0] == type)
            return p[1];
    return dflt;
}

const char *tushi_errstr(int64_t err)
{
    switch (-err) {
    case TUSHI_EINVAL: return "EINVAL";
    case TUSHI_EFAULT: return "EFAULT";
    case TUSHI_ENOSYS: return "ENOSYS";
    case TUSHI_ESRCH: return "ESRCH";
    case TUSHI_ENOENT: return "ENOENT";
    case TUSHI_EEXIST: return "EEXIST";
    case TUSHI_ENOSPC: return "ENOSPC";
    case TUSHI_EBADF: return "EBADF";
    case TUSHI_EISDIR: return "EISDIR";
    case TUSHI_ENOTDIR: return "ENOTDIR";
    case TUSHI_EIO: return "EIO";
    case TUSHI_ENOMEM: return "ENOMEM";
    case TUSHI_ENOTEMPTY: return "ENOTEMPTY";
    case TUSHI_EROFS: return "EROFS";
    case TUSHI_EACCES: return "EACCES";
    case TUSHI_ENOEXEC: return "ENOEXEC";
    case TUSHI_EPERM: return "EPERM";
    case TUSHI_ENOTTY: return "ENOTTY";
    case TUSHI_EAGAIN: return "EAGAIN";
    default: return "EUNKNOWN";
    }
}

/* ---- process ---- */

_Noreturn void exit(int code)
{
    tushi_syscall1(TUSHI_SYS_EXIT, (uint64_t)(int64_t)code);
    __builtin_unreachable();
}

int64_t getpid(void) { return tushi_syscall0(TUSHI_SYS_GETPID); }
int64_t getuid(void) { return tushi_syscall0(TUSHI_SYS_GETUID); }
int64_t getgid(void) { return tushi_syscall0(TUSHI_SYS_GETGID); }
int64_t getcaps(void) { return tushi_syscall0(TUSHI_SYS_GETCAPS); }
int64_t setuid(uint64_t uid) { return tushi_syscall1(TUSHI_SYS_SETUID, uid); }
int64_t setgid(uint64_t gid) { return tushi_syscall1(TUSHI_SYS_SETGID, gid); }
void yield(void) { tushi_syscall0(TUSHI_SYS_YIELD); }
void sleep_ticks(uint64_t t) { tushi_syscall1(TUSHI_SYS_SLEEP, t); }
int64_t ticks(void) { return tushi_syscall0(TUSHI_SYS_TICKS); }

static int64_t spawn_common(const char *path, char *const argv[],
                            const tushi_spawn_cred_t *cred)
{
    /* Blob: argv strings NUL-separated, terminated by an empty
     * string (one extra NUL). Bounded by the ABI constants. */
    char blob[TUSHI_SPAWN_BLOB_MAX];
    uint64_t len = 0;
    int argc = 0;
    if (!path || !path[0])
        return -TUSHI_EINVAL;
    if (!argv || !argv[0]) {
        char *const fallback[2] = {(char *)path, NULL};
        return spawn_common(path, fallback, cred);
    }
    for (int i = 0; argv[i]; i++) {
        uint64_t n = strlen(argv[i]) + 1;
        if (++argc > TUSHI_SPAWN_ARGC_MAX || len + n + 1 > sizeof(blob))
            return -TUSHI_EINVAL;
        memcpy(blob + len, argv[i], n);
        len += n;
    }
    blob[len++] = '\0'; /* empty-string terminator */
    if (!cred)
        return tushi_syscall3(TUSHI_SYS_SPAWN,
                              (uint64_t)(uintptr_t)path,
                              (uint64_t)(uintptr_t)blob, len);
    return tushi_syscall4(TUSHI_SYS_SPAWN_EX,
                          (uint64_t)(uintptr_t)path,
                          (uint64_t)(uintptr_t)blob, len,
                          (uint64_t)(uintptr_t)cred);
}

int64_t spawn(const char *path, char *const argv[])
{
    return spawn_common(path, argv, NULL);
}

int64_t spawn_ex(const char *path, char *const argv[],
                 uint32_t uid, uint32_t gid, uint32_t caps)
{
    tushi_spawn_cred_t cred = {uid, gid, caps, 0};
    return spawn_common(path, argv, &cred);
}

int64_t wait(int64_t pid, int32_t *status)
{
    int32_t local = 0;
    int64_t rc = tushi_syscall2(TUSHI_SYS_WAIT, (uint64_t)pid,
                                (uint64_t)(uintptr_t)(status ? status
                                                              : &local));
    return rc;
}

/* ---- memory ---- */

void *mmap(uint64_t len, uint64_t prot)
{
    int64_t rc = tushi_syscall2(TUSHI_SYS_MMAP, len, prot);
    return rc < 0 ? NULL : (void *)(uintptr_t)rc;
}

int64_t munmap(void *addr, uint64_t len)
{
    return tushi_syscall2(TUSHI_SYS_MUNMAP, (uint64_t)(uintptr_t)addr, len);
}

/* Allocator: arenas from mmap, address-ordered free list with
 * splitting and neighbour coalescing. Block header is 16 bytes;
 * payloads are 16-byte aligned. Arenas are never returned to the
 * kernel (a native process is short-lived; munmap is available
 * directly for large explicit mappings). */
typedef struct block {
    uint64_t size; /* payload size, multiple of 16 */
    struct block *next;
} block_t;

#define BLOCK_HDR 16u
#define ARENA_MIN (64u * 1024u)

static block_t *g_free; /* free blocks, sorted by address */

static uint64_t round16(uint64_t n) { return (n + 15u) & ~15ull; }

static int grow_arena(uint64_t need)
{
    uint64_t total = round16(need + BLOCK_HDR);
    if (total < ARENA_MIN)
        total = ARENA_MIN;
    total = (total + 4095u) & ~4095ull;
    uint8_t *mem = mmap(total, TUSHI_PROT_READ | TUSHI_PROT_WRITE);
    if (!mem)
        return 0;
    block_t *b = (block_t *)mem;
    b->size = total - BLOCK_HDR;
    b->next = NULL;
    /* Insert into the free list (coalescing via free()). */
    free((uint8_t *)b + BLOCK_HDR);
    return 1;
}

void *malloc(size_t size)
{
    if (size == 0)
        size = 16;
    uint64_t need = round16(size);
    for (;;) {
        block_t **link = &g_free;
        while (*link) {
            block_t *b = *link;
            if (b->size >= need) {
                if (b->size >= need + BLOCK_HDR + 16) {
                    /* Split: tail stays free. */
                    block_t *tail =
                        (block_t *)((uint8_t *)b + BLOCK_HDR + need);
                    tail->size = b->size - need - BLOCK_HDR;
                    tail->next = b->next;
                    *link = tail;
                    b->size = need;
                } else {
                    *link = b->next;
                }
                b->next = NULL;
                return (uint8_t *)b + BLOCK_HDR;
            }
            link = &b->next;
        }
        if (!grow_arena(need))
            return NULL;
    }
}

void free(void *ptr)
{
    if (!ptr)
        return;
    block_t *b = (block_t *)((uint8_t *)ptr - BLOCK_HDR);
    /* Insert sorted by address, then coalesce with neighbours. */
    block_t **link = &g_free;
    while (*link && *link < b)
        link = &(*link)->next;
    b->next = *link;
    *link = b;
    if (b->next &&
        (uint8_t *)b + BLOCK_HDR + b->size == (uint8_t *)b->next) {
        b->size += BLOCK_HDR + b->next->size;
        b->next = b->next->next;
    }
    /* Coalesce with the previous block, if any. */
    block_t *prev = g_free;
    if (prev != b) {
        while (prev && prev->next != b)
            prev = prev->next;
        if (prev &&
            (uint8_t *)prev + BLOCK_HDR + prev->size == (uint8_t *)b) {
            prev->size += BLOCK_HDR + b->size;
            prev->next = b->next;
        }
    }
}

void *calloc(size_t count, size_t size)
{
    if (size && count > (size_t)-1 / size)
        return NULL;
    void *p = malloc(count * size);
    if (p)
        memset(p, 0, count * size);
    return p;
}

void *realloc(void *ptr, size_t size)
{
    if (!ptr)
        return malloc(size);
    if (size == 0) {
        free(ptr);
        return NULL;
    }
    block_t *b = (block_t *)((uint8_t *)ptr - BLOCK_HDR);
    if (b->size >= round16(size))
        return ptr; /* keep the block; slack is harmless */
    void *np = malloc(size);
    if (!np)
        return NULL;
    memcpy(np, ptr, (size_t)b->size);
    free(ptr);
    return np;
}

/* ---- files ---- */

int64_t open(const char *path, uint64_t flags)
{
    return tushi_syscall2(TUSHI_SYS_OPEN, (uint64_t)(uintptr_t)path, flags);
}
int64_t read(int64_t fd, void *buf, uint64_t len)
{
    return tushi_syscall3(TUSHI_SYS_READ, (uint64_t)fd,
                          (uint64_t)(uintptr_t)buf, len);
}
int64_t write(int64_t fd, const void *buf, uint64_t len)
{
    return tushi_syscall3(TUSHI_SYS_WRITE, (uint64_t)fd,
                          (uint64_t)(uintptr_t)buf, len);
}
int64_t close(int64_t fd)
{
    return tushi_syscall1(TUSHI_SYS_CLOSE, (uint64_t)fd);
}
int64_t seek(int64_t fd, int64_t offset, int whence)
{
    return tushi_syscall3(TUSHI_SYS_SEEK, (uint64_t)fd, (uint64_t)offset,
                          (uint64_t)(int64_t)whence);
}
int64_t stat(const char *path, tushi_stat_t *out)
{
    return tushi_syscall2(TUSHI_SYS_STAT, (uint64_t)(uintptr_t)path,
                          (uint64_t)(uintptr_t)out);
}
int64_t listdir(const char *path, char *buf, uint64_t len)
{
    return tushi_syscall3(TUSHI_SYS_LISTDIR, (uint64_t)(uintptr_t)path,
                          (uint64_t)(uintptr_t)buf, len);
}
int64_t chmod(const char *path, uint64_t perms)
{
    return tushi_syscall2(TUSHI_SYS_CHMOD, (uint64_t)(uintptr_t)path, perms);
}
int64_t mkdir(const char *path)
{
    return tushi_syscall1(TUSHI_SYS_MKDIR, (uint64_t)(uintptr_t)path);
}
int64_t unlink(const char *path)
{
    return tushi_syscall1(TUSHI_SYS_UNLINK, (uint64_t)(uintptr_t)path);
}

/* ---- IPC ---- */

int64_t ipc_send(int64_t pid, const void *buf, uint64_t len)
{
    return tushi_syscall3(TUSHI_SYS_IPC_SEND, (uint64_t)pid,
                          (uint64_t)(uintptr_t)buf, len);
}
int64_t ipc_recv(tushi_ipc_msg_t *msg)
{
    return tushi_syscall1(TUSHI_SYS_IPC_RECV, (uint64_t)(uintptr_t)msg);
}

/* ---- strings / memory ---- */

size_t strlen(const char *s)
{
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

char *strcpy(char *dst, const char *src)
{
    size_t i = 0;
    while ((dst[i] = src[i]) != '\0')
        i++;
    return dst;
}

char *strncpy(char *dst, const char *src, size_t n)
{
    size_t i = 0;
    while (i < n && src[i]) {
        dst[i] = src[i];
        i++;
    }
    while (i < n)
        dst[i++] = '\0';
    return dst;
}

char *strcat(char *dst, const char *src)
{
    char *d = dst;
    while (*d)
        d++;
    while ((*d++ = *src++))
        ;
    return dst;
}
int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i] || !a[i])
            return (int)(uint8_t)a[i] - (int)(uint8_t)b[i];
    }
    return 0;
}

void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    for (size_t i = 0; i < n; i++)
        d[i] = s[i];
    return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    if (d < s) {
        for (size_t i = 0; i < n; i++)
            d[i] = s[i];
    } else {
        for (size_t i = n; i > 0; i--)
            d[i - 1] = s[i - 1];
    }
    return dst;
}

void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = dst;
    for (size_t i = 0; i < n; i++)
        d[i] = (uint8_t)c;
    return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;
    for (size_t i = 0; i < n; i++)
        if (x[i] != y[i])
            return (int)x[i] - (int)y[i];
    return 0;
}

const char *getenv(const char *name)
{
    if (!environ || !name)
        return NULL;
    size_t n = strlen(name);
    for (char **e = environ; *e; e++)
        if (strncmp(*e, name, n) == 0 && (*e)[n] == '=')
            return *e + n + 1;
    return NULL;
}

/* ---- output ---- */

/* Buffered writer over fd 1 so one printf is (usually) one write. */
typedef struct {
    char buf[512];
    uint64_t len;
    int64_t err;
    int total;
} out_t;

static void out_flush(out_t *o)
{
    if (o->len && !o->err) {
        int64_t rc = write(TUSHI_STDOUT, o->buf, o->len);
        if (rc < 0)
            o->err = rc;
        else
            o->total += (int)rc;
    }
    o->len = 0;
}

static void out_ch(out_t *o, char c)
{
    if (o->len == sizeof(o->buf))
        out_flush(o);
    o->buf[o->len++] = c;
}

static void out_str(out_t *o, const char *s)
{
    while (*s)
        out_ch(o, *s++);
}

static void out_u64(out_t *o, uint64_t v, unsigned base, int upper)
{
    char tmp[32];
    int i = 0;
    if (!v)
        tmp[i++] = '0';
    while (v) {
        unsigned digit = (unsigned)(v % base);
        tmp[i++] = (char)(digit < 10 ? '0' + digit
                                     : (upper ? 'A' : 'a') + digit - 10);
        v /= base;
    }
    while (i)
        out_ch(o, tmp[--i]);
}

int printf(const char *fmt, ...)
{
    out_t o = {{0}, 0, 0, 0};
    va_list ap;
    va_start(ap, fmt);
    for (const char *f = fmt; *f; f++) {
        if (*f != '%') {
            out_ch(&o, *f);
            continue;
        }
        f++;
        int wide = 0; /* l / ll / z: 64-bit argument */
        while (*f == 'l' || *f == 'z') {
            wide = 1;
            f++;
        }
        switch (*f) {
        case 's': {
            const char *s = va_arg(ap, const char *);
            out_str(&o, s ? s : "(null)");
            break;
        }
        case 'd':
        case 'i': {
            int64_t v = wide ? va_arg(ap, int64_t) : va_arg(ap, int);
            if (v < 0) {
                out_ch(&o, '-');
                out_u64(&o, (uint64_t)(-(v + 1)) + 1, 10, 0);
            } else {
                out_u64(&o, (uint64_t)v, 10, 0);
            }
            break;
        }
        case 'u':
            out_u64(&o, wide ? va_arg(ap, uint64_t) : va_arg(ap, unsigned),
                    10, 0);
            break;
        case 'x':
        case 'X':
            out_u64(&o, wide ? va_arg(ap, uint64_t) : va_arg(ap, unsigned),
                    16, *f == 'X');
            break;
        case 'p':
            out_str(&o, "0x");
            out_u64(&o, (uint64_t)(uintptr_t)va_arg(ap, void *), 16, 0);
            break;
        case 'c':
            out_ch(&o, (char)va_arg(ap, int));
            break;
        case '%':
            out_ch(&o, '%');
            break;
        case '\0':
            f--; /* trailing '%': stop cleanly */
            break;
        default: /* unsupported specifier: print it literally */
            out_ch(&o, '%');
            out_ch(&o, *f);
            break;
        }
    }
    va_end(ap);
    out_flush(&o);
    return o.err ? (int)o.err : o.total;
}

int puts(const char *s)
{
    int64_t rc = write(TUSHI_STDOUT, s, strlen(s));
    if (rc < 0)
        return (int)rc;
    int64_t rc2 = write(TUSHI_STDOUT, "\n", 1);
    return rc2 < 0 ? (int)rc2 : (int)(rc + rc2);
}

int putchar(int c)
{
    char ch = (char)c;
    int64_t rc = write(TUSHI_STDOUT, &ch, 1);
    return rc < 0 ? (int)rc : c;
}

/* ---- display / input / shm (M7) ---- */
int64_t fb_claim(tushi_fb_info_t *out)
{ return tushi_syscall1(TUSHI_SYS_FB_CLAIM, (uint64_t)(uintptr_t)out); }
int64_t fb_owner(void) { return tushi_syscall0(TUSHI_SYS_FB_OWNER); }
int64_t input_read(tushi_input_event_t *out, uint64_t timeout_ticks)
{ return tushi_syscall2(TUSHI_SYS_INPUT_READ,
                        (uint64_t)(uintptr_t)out, timeout_ticks); }
int64_t shm_create(uint64_t len, tushi_shm_info_t *out)
{ return tushi_syscall2(TUSHI_SYS_SHM_CREATE, len,
                        (uint64_t)(uintptr_t)out); }
int64_t shm_map(int64_t id, tushi_shm_info_t *out)
{ return tushi_syscall2(TUSHI_SYS_SHM_MAP, (uint64_t)id,
                        (uint64_t)(uintptr_t)out); }
int64_t shm_map_for(int64_t id, int64_t owner_pid, tushi_shm_info_t *out)
{ return tushi_syscall3(TUSHI_SYS_SHM_MAP_FOR, (uint64_t)id,
                        (uint64_t)owner_pid,
                        (uint64_t)(uintptr_t)out); }
int64_t shm_unmap(void *addr)
{ return tushi_syscall1(TUSHI_SYS_SHM_UNMAP, (uint64_t)(uintptr_t)addr); }
int64_t proc_list(tushi_proc_info_t *buf, uint64_t max)
{ return tushi_syscall2(TUSHI_SYS_PROC_LIST,
                        (uint64_t)(uintptr_t)buf, max); }
int64_t time_now(tushi_time_t *out)
{ return tushi_syscall1(TUSHI_SYS_TIME, (uint64_t)(uintptr_t)out); }
int64_t sysinfo(tushi_sysinfo_t *out)
{ return tushi_syscall1(TUSHI_SYS_SYSINFO, (uint64_t)(uintptr_t)out); }
int64_t hwinfo(tushi_hwinfo_t *out)
{ return tushi_syscall1(TUSHI_SYS_HWINFO, (uint64_t)(uintptr_t)out); }
int64_t ipc_trysend(int64_t pid, const void *buf, uint64_t len)
{ return tushi_syscall3(TUSHI_SYS_IPC_TRYSEND, (uint64_t)pid,
                        (uint64_t)(uintptr_t)buf, len); }
int64_t ipc_recv_timeout(tushi_ipc_msg_t *msg, uint64_t timeout_ticks)
{ return tushi_syscall2(TUSHI_SYS_IPC_RECV_TMO,
                        (uint64_t)(uintptr_t)msg, timeout_ticks); }
int64_t wait_nohang(int64_t pid, int32_t *status)
{ return tushi_syscall2(TUSHI_SYS_WAIT_NOHANG, (uint64_t)pid,
                        (uint64_t)(uintptr_t)status); }

/* ---- network / raw disk (M9/M10) ---- */
int64_t net_info(tushi_net_info_t *out)
{ return tushi_syscall1(TUSHI_SYS_NET_INFO, (uint64_t)(uintptr_t)out); }
int64_t net_ping(uint32_t ipv4_host_order)
{ return tushi_syscall1(TUSHI_SYS_NET_PING, ipv4_host_order); }
int64_t disk_info(uint64_t index, tushi_disk_info_t *out)
{ return tushi_syscall2(TUSHI_SYS_DISK_INFO, index,
                        (uint64_t)(uintptr_t)out); }
int64_t disk_read(uint64_t index, uint64_t lba, void *buf,
                  uint64_t sectors)
{ return tushi_syscall4(TUSHI_SYS_DISK_READ, index, lba,
                        (uint64_t)(uintptr_t)buf, sectors); }
int64_t disk_write(uint64_t index, uint64_t lba, const void *buf,
                   uint64_t sectors)
{ return tushi_syscall4(TUSHI_SYS_DISK_WRITE, index, lba,
                        (uint64_t)(uintptr_t)buf, sectors); }
