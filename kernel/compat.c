/* Compatibility runtime (M11 fase 5): pipes, fd-object routing,
 * Linux signals and futexes. See compat.h for the contracts and
 * docs/LINUX_RUNTIME.md for the honest limits (job control M16,
 * no SA_RESTART semantics, futex wake granularity one tick). */
#include <stddef.h>
#include "compat.h"
#include "kernel.h"
#include "hal.h"
#include "log.h"
#include "serial.h"
#include "pit.h"
#include "idt.h" /* irq_eoi_tick */
#include "vfs.h"
#include "ipc_sock.h"
#include "tushi/syscall.h"

/* ---------------- pipes ---------------- */

#define PIPE_MAX 32
#define PIPE_CAP 8192
#define PIPE_BUF_ATOMIC 4096

typedef struct {
    int used;
    uint8_t buf[PIPE_CAP];
    uint32_t head; /* read position */
    uint32_t len;  /* bytes buffered */
    int readers;
    int writers;
    uint32_t data_gen;
} pipe_t;
static pipe_t g_pipes[PIPE_MAX];

static pipe_t *pipe_of(int encoded)
{
    if (!FD_IS_PIPE(encoded))
        return NULL;
    int idx = FD_PIPE_IDX(encoded);
    if (idx < 0 || idx >= PIPE_MAX || !g_pipes[idx].used)
        return NULL;
    return &g_pipes[idx];
}

/* Caller holds t->fd_mutex (review M13 H1). */
static int fd_alloc_slot(task_t *t, int min_fd)
{
    int limit = process_fd_limit(t);
    for (int i = min_fd; i < limit; i++)
        if (t->fds[i] == FD_CLOSED)
            return i;
    return -1;
}

int fd_is_valid(task_t *t, int fd)
{
    /* Advisory snapshot only: callers that act on the object
     * must fd_pin() it; a sibling may close/reuse the slot the
     * instant this returns. */
    return fd >= 0 && fd < TASK_FD_MAX && t->fds[fd] != FD_CLOSED;
}

void fd_lock(task_t *t) { mutex_lock(t->fd_mutex); }
void fd_unlock(task_t *t) { mutex_unlock(t->fd_mutex); }

int64_t pipe_create(task_t *t, int flags, int fds_out[2])
{
    /* Whole allocation under fd_mutex: a sibling open/dup/pipe
     * cannot take either slot (review M13 H1). */
    fd_lock(t);
    int rslot = fd_alloc_slot(t, 0);
    int wslot = -1;
    if (rslot >= 0) {
        t->fds[rslot] = FD_CONSOLE_BASE - 10; /* reserve */
        wslot = fd_alloc_slot(t, 0);
        if (wslot < 0)
            t->fds[rslot] = FD_CLOSED;
    }
    if (rslot < 0 || wslot < 0) {
        fd_unlock(t);
        return -TUSHI_EMFILE;
    }
    uint64_t fl = hal_read_rflags();
    hal_cli();
    int idx = -1;
    for (int i = 0; i < PIPE_MAX; i++)
        if (!g_pipes[i].used) {
            idx = i;
            break;
        }
    if (idx >= 0) {
        pipe_t *pp = &g_pipes[idx];
        memset(pp, 0, sizeof(*pp));
        pp->used = 1;
        pp->readers = 1;
        pp->writers = 1;
    }
    if (fl & (1ULL << 9))
        hal_sti();
    if (idx < 0) {
        t->fds[rslot] = FD_CLOSED;
        fd_unlock(t);
        return -TUSHI_ENOMEM;
    }
    t->fds[rslot] = FD_PIPE_ENCODE(idx, 0);
    t->fds[wslot] = FD_PIPE_ENCODE(idx, 1);
    t->fd_flags[rslot] = flags;
    t->fd_flags[wslot] = flags;
    fds_out[0] = rslot;
    fds_out[1] = wslot;
    fd_unlock(t);
    return 0;
}

static void pipe_ref(int encoded)
{
    pipe_t *p = pipe_of(encoded);
    if (!p)
        return;
    uint64_t fl = hal_read_rflags();
    hal_cli();
    if (FD_PIPE_END(encoded) == 0)
        p->readers++;
    else
        p->writers++;
    if (fl & (1ULL << 9))
        hal_sti();
}

static void pipe_unref(int encoded)
{
    pipe_t *p = pipe_of(encoded);
    if (!p)
        return;
    uint64_t fl = hal_read_rflags();
    hal_cli();
    if (FD_PIPE_END(encoded) == 0)
        p->readers--;
    else
        p->writers--;
    if (p->readers <= 0 && p->writers <= 0)
        p->used = 0;
    if (fl & (1ULL << 9))
        hal_sti();
}

static int64_t pipe_read(task_t *t, int fd_flags, pipe_t *p,
                         uint64_t user_buf, uint64_t len)
{
    if (len == 0)
        return 0;
    if (!user_range_writable(user_buf, len))
        return -TUSHI_EFAULT;
    for (;;) {
        uint8_t buf[512];
        uint64_t n = 0;
        uint64_t fl = hal_read_rflags();
        hal_cli();
        if (p->len > 0) {
            n = len < p->len ? len : p->len;
            if (n > sizeof(buf))
                n = sizeof(buf);
            for (uint64_t i = 0; i < n; i++)
                buf[i] = p->buf[(p->head + i) % PIPE_CAP];
            p->head = (p->head + (uint32_t)n) % PIPE_CAP;
            p->len -= (uint32_t)n;
        }
        int eof = p->len == 0 && n == 0 && p->writers <= 0;
        if (fl & (1ULL << 9))
            hal_sti();
        if (n > 0) {
            if (copy_to_user(user_buf, buf, n) != 0)
                return -TUSHI_EFAULT;
            return (int64_t)n;
        }
        if (eof)
            return 0;
        if (fd_flags & FD_FLAG_NONBLOCK)
            return -TUSHI_EAGAIN;
        if (signal_deliverable(t))
            return -TUSHI_EINTR;
        task_sleep(1);
    }
}

/* kbuf != NULL: source is a kernel buffer (sendfile); else
 * user_buf is copied in chunk by chunk. */
static int64_t pipe_write(task_t *t, int fd_flags, pipe_t *p,
                          uint64_t user_buf, const uint8_t *kbuf,
                          uint64_t len)
{
    if (len == 0)
        return 0;
    uint64_t done = 0;
    while (done < len) {
        uint8_t buf[512];
        uint64_t chunk = len - done;
        if (chunk > sizeof(buf))
            chunk = sizeof(buf);
        /* Validate + stage before touching the ring. */
        if (kbuf)
            memcpy(buf, kbuf + done, chunk);
        else if (copy_from_user(buf, user_buf + done, chunk) != 0)
            return done ? (int64_t)done : -TUSHI_EFAULT;
        uint64_t fl = hal_read_rflags();
        hal_cli();
        if (p->readers <= 0) {
            if (fl & (1ULL << 9))
                hal_sti();
            if (done)
                return (int64_t)done;
            /* SIGPIPE + EPIPE, like Linux. If the app ignores or
             * blocks SIGPIPE it just sees EPIPE. */
            signal_send(t, 13);
            return -TUSHI_EPIPE;
        }
        uint32_t space = PIPE_CAP - p->len;
        /* Atomicity: a write of <= PIPE_BUF blocks until the
         * whole write fits (unless nonblocking / partial). */
        uint64_t want = len - done;
        int must_wait = space == 0 ||
            (done == 0 && len <= PIPE_BUF_ATOMIC && space < want);
        if (must_wait) {
            if (fl & (1ULL << 9))
                hal_sti();
            if (fd_flags & FD_FLAG_NONBLOCK)
                return done ? (int64_t)done : -TUSHI_EAGAIN;
            if (signal_deliverable(t))
                return done ? (int64_t)done : -TUSHI_EINTR;
            task_sleep(1);
            continue;
        }
        if (chunk > space)
            chunk = space;
        uint32_t tail = (p->head + p->len) % PIPE_CAP;
        for (uint64_t i = 0; i < chunk; i++)
            p->buf[(tail + i) % PIPE_CAP] = buf[i];
        p->len += (uint32_t)chunk;
        p->data_gen++;
        if (fl & (1ULL << 9))
            hal_sti();
        done += chunk;
    }
    return (int64_t)done;
}

/* ---------------- console fd objects ---------------- */

static int64_t console_read_fd(task_t *t, uint64_t user_buf, uint64_t len)
{
    if (len == 0)
        return 0;
    int gate = tty_read_gate(t); /* SIGTTIN background (M16) */
    if (gate != 0)
        return gate;
    if (!user_range_writable(user_buf, len))
        return -TUSHI_EFAULT;
    char buf[256];
    uint64_t want = len < sizeof(buf) ? len : sizeof(buf);
    for (;;) {
        uint64_t got = 0;
        uint64_t fl = hal_read_rflags();
        hal_cli();
        while (got < want) {
            int c = serial_rx_getc();
            if (c < 0)
                break;
            buf[got++] = (char)c;
            if (c == '\n' || c == '\r')
                break;
        }
        if (fl & (1ULL << 9))
            hal_sti();
        if (got > 0) {
            if (copy_to_user(user_buf, buf, got) != 0)
                return -TUSHI_EFAULT;
            return (int64_t)got;
        }
        if (signal_deliverable(t))
            return -TUSHI_EINTR;
        task_sleep(1); /* IRQ fills the ring; 10 ms poll */
    }
}

static int64_t console_write_fd(uint64_t user_buf, uint64_t len)
{
    char buf[512];
    uint64_t done = 0;
    serial_lock();
    while (done < len) {
        uint64_t chunk = len - done;
        if (chunk > sizeof(buf))
            chunk = sizeof(buf);
        if (copy_from_user(buf, user_buf + done, chunk) != 0) {
            serial_unlock();
            return done ? (int64_t)done : -TUSHI_EFAULT;
        }
        for (uint64_t i = 0; i < chunk; i++) {
            if (buf[i] == '\n')
                serial_putc('\r');
            serial_putc(buf[i]);
        }
        done += chunk;
    }
    serial_unlock();
    return (int64_t)done;
}

/* ---------------- fd routing ---------------- */

int fd_pin(task_t *t, int fd, int *flags_out)
{
    if (fd < 0 || fd >= TASK_FD_MAX)
        return FD_CLOSED;
    fd_lock(t);
    int v = t->fds[fd];
    if (flags_out)
        *flags_out = v == FD_CLOSED ? 0 : t->fd_flags[fd];
    if (v >= 0)
        vfs_fd_ref(v); /* fd_mutex -> g_fs_mutex (declared) */
    else if (FD_IS_PIPE(v))
        pipe_ref(v);
    else if (FD_IS_IPC(v))
        ipc_ref(v);
    fd_unlock(t);
    return v;
}

static void fd_unref_value(int v)
{
    if (v >= 0)
        vfs_fd_unref(v);
    else if (FD_IS_PIPE(v))
        pipe_unref(v);
    else if (FD_IS_IPC(v))
        ipc_unref(v);
    /* console: nothing to release */
}

void fd_unpin(int encoded) { fd_unref_value(encoded); }

/* ipc_sock returns Linux errno; the fd layer speaks TUSHI_E*.
 * Socket-specific errnos with no native twin collapse to EIO /
 * EPIPE here; the socket syscalls call ipc_sock directly and
 * keep the exact Linux value. */
static int64_t ipc_to_tushi(int64_t rc)
{
    if (rc >= 0)
        return rc;
    switch (-rc) {
    case 4: return -TUSHI_EINTR;
    case 9: return -TUSHI_EBADF;
    case 11: return -TUSHI_EAGAIN;
    case 12: return -TUSHI_ENOMEM;
    case 13: return -TUSHI_EACCES;
    case 14: return -TUSHI_EFAULT;
    case 22: return -TUSHI_EINVAL;
    case 24: return -TUSHI_EMFILE;
    case 32: return -TUSHI_EPIPE;
    case 104: return -TUSHI_EPIPE; /* ECONNRESET on read/write */
    case 107: return -TUSHI_EPIPE; /* ENOTCONN */
    default: return -TUSHI_EIO;
    }
}

int64_t fd_read(task_t *t, int fd, uint64_t user_buf, uint64_t len)
{
    if (len > TUSHI_SYSCALL_MAX_TRANSFER)
        return -TUSHI_EINVAL;
    int flags = 0;
    int v = fd_pin(t, fd, &flags);
    if (v == FD_CLOSED)
        return -TUSHI_EBADF;
    int64_t rc;
    if (flags & FD_FLAG_PATH)
        rc = -TUSHI_EBADF; /* O_PATH: no I/O, like Linux */
    else if (FD_IS_CONSOLE(v)) {
        if (v != FD_CONSOLE_BASE) /* stdout/stderr not readable */
            rc = -TUSHI_EBADF;
        else if ((flags & FD_FLAG_NONBLOCK) &&
                 !serial_rx_available())
            rc = -TUSHI_EAGAIN;
        else
            rc = console_read_fd(t, user_buf, len);
    } else if (FD_IS_PIPE(v)) {
        if (FD_PIPE_END(v) != 0)
            rc = -TUSHI_EBADF;
        else {
            pipe_t *pp = pipe_of(v);
            rc = pp ? pipe_read(t, flags, pp, user_buf, len)
                    : -TUSHI_EBADF;
        }
    } else if (FD_IS_IPC(v)) {
        rc = ipc_to_tushi(ipc_read(t, v, flags, user_buf, len));
    } else {
        rc = vfs_read_idx(v, user_buf, len);
    }
    fd_unpin(v);
    return rc;
}

int64_t fd_write(task_t *t, int fd, uint64_t user_buf, uint64_t len)
{
    if (len > TUSHI_SYSCALL_MAX_TRANSFER)
        return -TUSHI_EINVAL;
    int flags = 0;
    int v = fd_pin(t, fd, &flags);
    if (v == FD_CLOSED)
        return -TUSHI_EBADF;
    int64_t rc;
    if (flags & FD_FLAG_PATH)
        rc = -TUSHI_EBADF; /* O_PATH: no I/O, like Linux */
    else if (FD_IS_CONSOLE(v)) {
        if (v == FD_CONSOLE_BASE) /* stdin not writable */
            rc = -TUSHI_EBADF;
        else
            rc = console_write_fd(user_buf, len);
    } else if (FD_IS_PIPE(v)) {
        if (FD_PIPE_END(v) != 1)
            rc = -TUSHI_EBADF;
        else {
            pipe_t *pp = pipe_of(v);
            rc = pp ? pipe_write(t, flags, pp, user_buf, NULL, len)
                    : -TUSHI_EBADF;
        }
    } else if (FD_IS_IPC(v)) {
        rc = ipc_to_tushi(ipc_write(t, v, flags, user_buf, len));
    } else {
        rc = vfs_write_idx(v, user_buf, len);
    }
    fd_unpin(v);
    return rc;
}

/* Kernel-buffer write (sendfile out-fd): same routing and
 * blocking/EPIPE semantics as fd_write, source is kernel
 * memory. Regular files write at the fd offset (append: at
 * EOF) and advance it, like write(2). */
int64_t fd_write_kernel(task_t *t, int fd, const uint8_t *kbuf,
                        uint64_t len)
{
    if (len > TUSHI_SYSCALL_MAX_TRANSFER)
        return -TUSHI_EINVAL;
    int flags = 0;
    int v = fd_pin(t, fd, &flags);
    if (v == FD_CLOSED)
        return -TUSHI_EBADF;
    int64_t rc;
    if (FD_IS_CONSOLE(v)) {
        if (v == FD_CONSOLE_BASE)
            rc = -TUSHI_EBADF;
        else {
            serial_lock();
            for (uint64_t i = 0; i < len; i++) {
                if (kbuf[i] == '\n')
                    serial_putc('\r');
                serial_putc((char)kbuf[i]);
            }
            serial_unlock();
            rc = (int64_t)len;
        }
    } else if (FD_IS_PIPE(v)) {
        if (FD_PIPE_END(v) != 1)
            rc = -TUSHI_EBADF;
        else {
            pipe_t *pp = pipe_of(v);
            rc = pp ? pipe_write(t, flags, pp, 0, kbuf, len)
                    : -TUSHI_EBADF;
        }
    } else if (FD_IS_IPC(v)) {
        rc = ipc_to_tushi(ipc_send_kernel(t, v, flags, kbuf, len,
                                          0, NULL, 0));
    } else {
        int info = vfs_fd_info_idx(v);
        if (info < 0 || !(info & 2))
            rc = -TUSHI_EBADF;
        else if (info & 4)
            rc = -TUSHI_EISDIR;
        else {
            int64_t off;
            if (info & 8) { /* append: EOF */
                tushi_stat_t st;
                off = vfs_fstat_idx(v, &st) == 0
                          ? (int64_t)st.size
                          : -1;
            } else
                off = vfs_seek_idx(v, 0, TUSHI_SEEK_CUR);
            if (off < 0)
                rc = -TUSHI_ESPIPE;
            else {
                rc = vfs_pwrite_idx(v, kbuf, len, (uint64_t)off);
                if (rc > 0 && !(info & 8))
                    vfs_seek_idx(v, off + rc, TUSHI_SEEK_SET);
            }
        }
    }
    fd_unpin(v);
    return rc;
}

/* Caller holds fd_mutex. */
static int64_t fd_close_locked(task_t *t, int fd)
{
    if (fd < 0 || fd >= TASK_FD_MAX || t->fds[fd] == FD_CLOSED)
        return -TUSHI_EBADF;
    int v = t->fds[fd];
    t->fds[fd] = FD_CLOSED;
    t->fd_flags[fd] = 0;
    fd_unref_value(v); /* fd_mutex -> g_fs_mutex (declared) */
    return 0;
}

int64_t fd_close(task_t *t, int fd)
{
    fd_lock(t);
    int64_t rc = fd_close_locked(t, fd);
    fd_unlock(t);
    return rc;
}

void fd_close_all(task_t *t)
{
    fd_lock(t);
    for (int i = 0; i < TASK_FD_MAX; i++)
        if (t->fds[i] != FD_CLOSED)
            fd_close_locked(t, i);
    fd_unlock(t);
}

int64_t fd_seek(task_t *t, int fd, int64_t offset, int whence)
{
    int flags = 0;
    int v = fd_pin(t, fd, &flags);
    if (v == FD_CLOSED)
        return -TUSHI_EBADF;
    int64_t rc = (flags & FD_FLAG_PATH) ? -TUSHI_EBADF
                 : v < 0 ? -TUSHI_ESPIPE
                       : vfs_seek_idx(v, offset, whence);
    fd_unpin(v);
    return rc;
}

int64_t fd_dup(task_t *t, int oldfd, int newfd, int min_fd,
               int cloexec)
{
    /* Whole operation under fd_mutex (review M13 H1): the old
     * object, the target slot and the flags cannot be torn by
     * a sibling open/close/dup2, including while the refcount
     * helpers park on g_fs_mutex. RLIMIT_NOFILE (review M1):
     * an explicit newfd at/above the soft limit is EBADF, a
     * F_DUPFD floor at/above it is EINVAL, like Linux. */
    fd_lock(t);
    int64_t rc;
    int limit = process_fd_limit(t);
    if (oldfd < 0 || oldfd >= TASK_FD_MAX ||
        t->fds[oldfd] == FD_CLOSED) {
        rc = -TUSHI_EBADF;
        goto out;
    }
    if (newfd >= 0) {
        if (newfd >= limit) {
            rc = -TUSHI_EBADF;
            goto out;
        }
        if (newfd == oldfd) {
            rc = newfd;
            goto out;
        }
    } else {
        if (min_fd < 0 || min_fd >= limit) {
            rc = -TUSHI_EINVAL;
            goto out;
        }
        newfd = fd_alloc_slot(t, min_fd);
        if (newfd < 0) {
            rc = -TUSHI_EMFILE;
            goto out;
        }
    }
    {
        int v = t->fds[oldfd];
        if (v >= 0)
            vfs_fd_ref(v);
        else if (FD_IS_PIPE(v))
            pipe_ref(v);
        else if (FD_IS_IPC(v))
            ipc_ref(v);
        if (t->fds[newfd] != FD_CLOSED)
            fd_close_locked(t, newfd);
        t->fds[newfd] = v;
        /* dup shares file status flags (NONBLOCK/PATH);
         * only CLOEXEC is per-descriptor. */
        t->fd_flags[newfd] =
            (t->fd_flags[oldfd] &
             (FD_FLAG_NONBLOCK | FD_FLAG_PATH)) |
            (cloexec ? FD_FLAG_CLOEXEC : 0);
        rc = newfd;
    }
out:
    fd_unlock(t);
    return rc;
}

void fd_table_copy(task_t *dst, task_t *src)
{
    /* Snapshot under the source fd_mutex (review M13 H1): a
     * sibling churning open/close/dup cannot tear the copy or
     * skew refcounts. dst is a fresh, unpublished process. */
    fd_lock(src);
    for (int i = 0; i < TASK_FD_MAX; i++) {
        int v = src->fds[i];
        dst->fds[i] = v;
        dst->fd_flags[i] = src->fd_flags[i];
        if (v >= 0)
            vfs_fd_ref(v);
        else if (FD_IS_PIPE(v))
            pipe_ref(v);
        else if (FD_IS_IPC(v))
            ipc_ref(v);
    }
    fd_unlock(src);
}

#define POLLIN_ 1
#define POLLOUT_ 4
#define POLLERR_ 8
#define POLLHUP_ 16
#define POLLNVAL_ 32

int fd_poll(task_t *t, int fd, int events)
{
    (void)events;
    int v = fd_pin(t, fd, NULL);
    if (v == FD_CLOSED)
        return POLLNVAL_;
    int r;
    if (FD_IS_CONSOLE(v)) {
        r = v == FD_CONSOLE_BASE
                ? (serial_rx_available() ? POLLIN_ : 0)
                : POLLOUT_;
    } else if (FD_IS_PIPE(v)) {
        pipe_t *pp = pipe_of(v);
        if (!pp)
            r = POLLERR_;
        else if (FD_PIPE_END(v) == 0) {
            r = 0;
            if (pp->len > 0)
                r |= POLLIN_;
            if (pp->writers <= 0)
                r |= POLLHUP_ | (pp->len > 0 ? POLLIN_ : 0);
        } else {
            r = 0;
            if (pp->readers <= 0)
                r = POLLERR_ | POLLHUP_;
            else if (pp->len < PIPE_CAP)
                r = POLLOUT_;
        }
    } else if (FD_IS_IPC(v)) {
        r = ipc_poll(t, v, events);
    } else {
        int info = vfs_fd_info_idx(v);
        if (info < 0)
            r = POLLNVAL_;
        else {
            r = 0;
            if (info & 1)
                r |= POLLIN_;
            if (info & 2)
                r |= POLLOUT_;
        }
    }
    fd_unpin(v);
    return r;
}

uint32_t fd_data_gen(task_t *t, int fd)
{
    int v = fd_pin(t, fd, NULL);
    if (v == FD_CLOSED)
        return 0;
    uint32_t gen = 0;
    if (FD_IS_PIPE(v)) {
        pipe_t *pp = pipe_of(v);
        gen = pp ? pp->data_gen : 0;
    } else if (FD_IS_IPC(v)) {
        gen = ipc_data_gen(v);
    }
    fd_unpin(v);
    return gen;
}

int64_t fd_readable(task_t *t, int fd)
{
    int v = fd_pin(t, fd, NULL);
    if (v == FD_CLOSED)
        return -1;
    int64_t r = -1;
    if (FD_IS_PIPE(v) && FD_PIPE_END(v) == 0) {
        pipe_t *pp = pipe_of(v);
        r = pp ? pp->len : -1;
    } else if (FD_IS_CONSOLE(v) && v == FD_CONSOLE_BASE) {
        r = serial_rx_available() ? 1 : 0;
    } else if (FD_IS_IPC(v)) {
        r = ipc_readable(t, v);
    }
    fd_unpin(v);
    return r;
}

/* ---------------- signals ---------------- */

/* Default actions: 0 terminate, 1 ignore, 2 stop (unsupported). */
static const uint8_t g_sig_default[32] = {
    0, /* 0 unused */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, /* HUP INT QUIT ILL TRAP ABRT BUS FPE KILL USR1 */
    0, 0, 0, 0, 0, 0, 1, 1, 2, 2, /* SEGV USR2 PIPE ALRM TERM STKFLT CHLD CONT STOP TSTP */
    2, 2, 1, 0, 0, 0, 0, 0, 0, 1, /* TTIN TTOU URG XCPU XFSZ VTALRM PROF WINCH IO PWR */
    0,                             /* SYS */
};

#define SA_ONSTACK_ 0x08000000ULL
#define SA_NODEFER_ 0x40000000ULL
#define SA_RESETHAND_ 0x80000000ULL
#define SS_ONSTACK_ 1
#define SS_DISABLE_ 2
#define SIG_UNBLOCKABLE ((1ULL << (9 - 1)) | (1ULL << (19 - 1)))

static process_t *task_proc(task_t *t)
{
    return t->is_user ? (process_t *)t->proc : NULL;
}

static int sig_action(task_t *t, int sig)
{
    process_t *p = task_proc(t);
    if (!p || sig < 1 || sig > 31)
        return 0;
    uint64_t h = p->sigactions[sig].handler;
    if (h == 1)
        return 1; /* SIG_IGN */
    if (h != 0)
        return 3; /* handler */
    return g_sig_default[sig];
}

int signal_deliverable(task_t *t)
{
    if (!t->is_user || t->personality != PERSONALITY_LINUX)
        return 0;
    uint64_t pending = t->pending_signals & ~t->blocked_signals;
    pending |= t->pending_signals & SIG_UNBLOCKABLE;
    for (int sig = 1; sig <= 31; sig++) {
        if (!(pending & (1ULL << (sig - 1))))
            continue;
        int a = sig_action(t, sig);
        if (a == 0 || a == 2 || a == 3)
            return 1; /* fatal, stop (M16) or handler: EINTR */
    }
    return 0;
}

/* ---- M16 job control helpers ---- */
#define SIGKILL_ 9
#define SIGCONT_ 18
#define SIGSTOP_ 19
#define SIGCHLD_ 17
#define SIGTTIN_ 21
#define SIGTTOU_ 22
#define STOP_SIG_MASK ((1ULL << (19 - 1)) | (1ULL << (20 - 1)) | \
                       (1ULL << (21 - 1)) | (1ULL << (22 - 1)))

int signal_blocked_or_ignored(task_t *t, int sig)
{
    if (sig < 1 || sig > 31)
        return 0;
    if (t->blocked_signals & (1ULL << (sig - 1)))
        return 1;
    return sig_action(t, sig) == 1;
}

/* Leader task of dst's thread group (wait-report fields live
 * there), or dst itself when the leader is gone. */
static task_t *group_leader(task_t *dst)
{
    task_t *l = task_by_pid(dst->tgid);
    return l ? l : dst;
}

/* SIGCHLD to the leader's parent. Caller holds cli. */
static void notify_parent(task_t *leader)
{
    if (leader->parent_pid <= 0 ||
        leader->parent_pid == leader->id)
        return;
    task_t *par = task_by_pid(leader->parent_pid);
    if (par && par->is_user &&
        par->personality == PERSONALITY_LINUX) {
        par->pending_signals |= 1ULL << (SIGCHLD_ - 1);
        if (par->state == TASK_SLEEPING && signal_deliverable(par))
            par->state = TASK_RUNNABLE;
    }
}

/* Stop every thread of dst's process. Caller holds cli. */
static void stop_process(task_t *dst, int sig)
{
    task_t *leader = group_leader(dst);
    int was_stopped = leader->stopped;
    for (int i = 0; i < TASK_MAX; i++) {
        task_t *o = task_by_index(i);
        if (!o || !o->is_user || o->tgid != dst->tgid ||
            o->proc != dst->proc || o->state == TASK_ZOMBIE ||
            o->state == TASK_REAPING)
            continue;
        o->stopped = 1;
        o->pending_signals &= ~(1ULL << (SIGCONT_ - 1));
    }
    leader->stop_signal = sig;
    leader->stop_reported = 0;
    leader->cont_pending = 0;
    leader->job_seq++;
    if (!was_stopped)
        notify_parent(leader);
}

/* Resume every thread of dst's process. Caller holds cli.
 * Returns 1 when it was stopped. */
static int cont_process(task_t *dst)
{
    task_t *leader = group_leader(dst);
    int was_stopped = leader->stopped;
    for (int i = 0; i < TASK_MAX; i++) {
        task_t *o = task_by_index(i);
        if (!o || !o->is_user || o->tgid != dst->tgid ||
            o->proc != dst->proc || o->state == TASK_ZOMBIE ||
            o->state == TASK_REAPING)
            continue;
        o->stopped = 0;
        o->pending_signals &= ~STOP_SIG_MASK;
        if (o->state == TASK_SLEEPING && signal_deliverable(o))
            o->state = TASK_RUNNABLE;
    }
    if (was_stopped) {
        leader->cont_pending = 1;
        leader->job_seq++;
        notify_parent(leader);
    }
    return was_stopped;
}

void signal_park_if_stopped(void)
{
    task_t *t = task_current();
    while (t->stopped) {
        uint64_t fl = hal_read_rflags();
        schedule(); /* pick_next never returns a stopped task */
        if (fl & (1ULL << 9))
            hal_sti();
    }
}

/* ---- console tty foreground group (M16) ---- */
static int g_tty_fg_pgid; /* 0 = unclaimed: no read gate */

int tty_fg_pgrp(void)
{
    if (!g_tty_fg_pgid)
        return 0;
    for (int i = 0; i < TASK_MAX; i++) {
        task_t *o = task_by_index(i);
        if (o && o->is_user && o->pgid == g_tty_fg_pgid &&
            o->state != TASK_ZOMBIE && o->state != TASK_REAPING)
            return g_tty_fg_pgid;
    }
    g_tty_fg_pgid = 0; /* foreground group died: unclaim, so a
                          later console reader is not wedged */
    return 0;
}

void tty_set_fg_pgrp(int pgid)
{
    g_tty_fg_pgid = pgid;
}

int tty_read_gate(task_t *t)
{
    if (!t->is_user || t->personality != PERSONALITY_LINUX)
        return 0; /* native console users: not job-controlled */
    int fg = tty_fg_pgrp();
    if (!fg || t->pgid == fg)
        return 0;
    if (signal_blocked_or_ignored(t, SIGTTIN_))
        return -TUSHI_EIO; /* Linux: blocked/ignored SIGTTIN */
    signal_send(t, SIGTTIN_);
    return -TUSHI_EINTR; /* stops at the syscall boundary */
}

int signal_send(task_t *dst, int sig)
{
    if (sig < 0 || sig > 31)
        return -TUSHI_EINVAL;
    if (sig == 0)
        return 0; /* existence probe */
    if (!dst->is_user)
        return -TUSHI_EPERM;
    uint64_t fl = hal_read_rflags();
    hal_cli();
    int rc = 0;
    if (sig == SIGCONT_) {
        /* Resumes even when blocked/ignored (POSIX); pending
         * stop signals are discarded. A handler still gets
         * the signal delivered (pending until unblocked). */
        cont_process(dst);
        if (sig_action(dst, sig) == 3)
            dst->pending_signals |= 1ULL << (sig - 1);
        if (dst->state == TASK_SLEEPING && signal_deliverable(dst))
            dst->state = TASK_RUNNABLE;
    } else if (g_sig_default[sig] == 2 &&
               sig_action(dst, sig) != 3) {
        /* Stop signal, default disposition. */
        if (dst->personality != PERSONALITY_LINUX) {
            rc = -TUSHI_ENOSYS; /* native tasks: declared */
        } else if (sig_action(dst, sig) == 1) {
            /* SIG_IGN: dropped, no stop. */
        } else if (sig != SIGSTOP_ &&
                   (dst->blocked_signals & (1ULL << (sig - 1)))) {
            dst->pending_signals |= 1ULL << (sig - 1);
        } else {
            stop_process(dst, sig);
        }
    } else {
        if (sig == SIGKILL_) {
            /* A stopped process dies: resume so the tick /
             * syscall boundary can terminate it. */
            for (int i = 0; i < TASK_MAX; i++) {
                task_t *o = task_by_index(i);
                if (o && o->is_user && o->tgid == dst->tgid &&
                    o->proc == dst->proc)
                    o->stopped = 0;
            }
        }
        dst->pending_signals |= 1ULL << (sig - 1);
        if (dst->state == TASK_SLEEPING && signal_deliverable(dst))
            dst->state = TASK_RUNNABLE;
    }
    if (fl & (1ULL << 9))
        hal_sti();
    return rc;
}

/* Saved user context, source-agnostic. */
typedef struct {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rip, rflags, rsp;
} sig_ctx_t;

#define SIGFRAME_SIZE 560 /* pretcode + siginfo128 + ucontext424, pad */
#define SIGINFO_OFF 8
#define UCONTEXT_OFF 136
#define MCONTEXT_OFF (UCONTEXT_OFF + 40)
#define SIGMASK_OFF (UCONTEXT_OFF + 296)

/* Build the signal frame on the user stack. Returns the frame
 * VA or 0 on a bad stack. Updates the blocked mask. */
static uint64_t build_sigframe(task_t *t, int sig, const sig_ctx_t *ctx,
                               int si_code, uint64_t fault_addr)
{
    process_t *p = task_proc(t);
    sigaction_t *sa = &p->sigactions[sig];
    uint8_t frame[SIGFRAME_SIZE];
    memset(frame, 0, sizeof(frame));
    uint64_t restorer = sa->restorer ? sa->restorer : p->sig_restorer_va;
    memcpy(frame + 0, &restorer, 8);
    /* siginfo_t: signo, errno, code, then _kill pid/uid or
     * _sigfault addr at offset 16. */
    int32_t signo = sig, code = si_code;
    memcpy(frame + SIGINFO_OFF + 0, &signo, 4);
    memcpy(frame + SIGINFO_OFF + 8, &code, 4);
    if (fault_addr) {
        memcpy(frame + SIGINFO_OFF + 16, &fault_addr, 8);
    } else {
        int32_t pid = task_current()->id;
        int32_t uid = task_current()->uid;
        memcpy(frame + SIGINFO_OFF + 16, &pid, 4);
        memcpy(frame + SIGINFO_OFF + 20, &uid, 4);
    }
    /* ucontext: uc_mcontext gregs in x86-64 order. */
    uint64_t gregs[23] = {
        ctx->r8, ctx->r9, ctx->r10, ctx->r11, ctx->r12, ctx->r13,
        ctx->r14, ctx->r15, ctx->rdi, ctx->rsi, ctx->rbp, ctx->rbx,
        ctx->rdx, ctx->rax, ctx->rcx, ctx->rsp, ctx->rip, ctx->rflags,
        0x23, 0, 0, 0, fault_addr,
    };
    memcpy(frame + MCONTEXT_OFF, gregs, sizeof(gregs));
    uint64_t old_mask = t->blocked_signals;
    memcpy(frame + SIGMASK_OFF, &old_mask, 8);
    /* ucontext uc_stack (offset 16): the thread's alternate
     * signal stack, SS_ONSTACK when the interrupted rsp was
     * already on it, SS_DISABLE when none is installed. */
    int on_alt = t->altstack_sp &&
                 ctx->rsp >= t->altstack_sp &&
                 ctx->rsp < t->altstack_sp + t->altstack_size;
    {
        uint64_t uc_sp = t->altstack_sp;
        int32_t uc_flags = !t->altstack_sp ? SS_DISABLE_
                           : on_alt        ? SS_ONSTACK_
                                           : 0;
        uint64_t uc_size = t->altstack_size;
        memcpy(frame + UCONTEXT_OFF + 16, &uc_sp, 8);
        memcpy(frame + UCONTEXT_OFF + 24, &uc_flags, 4);
        memcpy(frame + UCONTEXT_OFF + 32, &uc_size, 8);
    }

    uint64_t sp;
    if ((sa->flags & SA_ONSTACK_) && t->altstack_sp && !on_alt) {
        /* SA_ONSTACK (sigaltstack 131): frame at the top of
         * the alternate stack, no red zone there. Nested
         * signals while already on it stay on it (Linux). */
        uint64_t top = t->altstack_sp + t->altstack_size;
        if (top < t->altstack_sp || top < SIGFRAME_SIZE + 16)
            return 0;
        sp = (top - SIGFRAME_SIZE) & ~15ULL;
        sp -= 8; /* handler entry rsp % 16 == 8 */
        if (sp < t->altstack_sp ||
            !tushi_user_range_ok(sp, SIGFRAME_SIZE))
            return 0;
    } else {
        sp = (ctx->rsp - 128 - SIGFRAME_SIZE) & ~15ULL;
        sp -= 8; /* handler entry rsp % 16 == 8, like after a call */
        if (sp >= ctx->rsp || !tushi_user_range_ok(sp, SIGFRAME_SIZE))
            return 0;
    }
    if (copy_to_user(sp, frame, SIGFRAME_SIZE) != 0)
        return 0;
    /* Block the signal (unless SA_NODEFER) plus sa_mask. */
    t->blocked_signals |= sa->mask & ~SIG_UNBLOCKABLE;
    if (!(sa->flags & SA_NODEFER_))
        t->blocked_signals |= 1ULL << (sig - 1);
    t->blocked_signals &= ~SIG_UNBLOCKABLE;
    if (sa->flags & SA_RESETHAND_) {
        sa->handler = 0;
        sa->flags = 0;
        sa->restorer = 0;
        sa->mask = 0;
    }
    return sp;
}

/* Pick the next deliverable signal; clears it from pending.
 * Returns sig, or 0 when none. Ignored signals are dropped. */
static int pick_signal(task_t *t, int forced_sig)
{
    if (forced_sig > 0) {
        t->pending_signals &= ~(1ULL << (forced_sig - 1));
        return forced_sig;
    }
    for (;;) {
        uint64_t pending = t->pending_signals & ~t->blocked_signals;
        pending |= t->pending_signals & SIG_UNBLOCKABLE;
        int found = 0;
        for (int sig = 1; sig <= 31; sig++) {
            if (pending & (1ULL << (sig - 1))) {
                found = sig;
                break;
            }
        }
        if (!found)
            return 0;
        t->pending_signals &= ~(1ULL << (found - 1));
        if (sig_action(t, found) == 1)
            continue; /* ignored: drop and look for the next */
        return found;
    }
}

void signal_deliver_syscall(syscall_frame_t *f)
{
    task_t *t = task_current();
    if (!t->is_user || t->personality != PERSONALITY_LINUX)
        return;
    if (t->group_exit_pending) {
        t->exit_signal = 0;
        task_exit(t->group_exit_code);
    }
    /* kill(self, SIGSTOP/SIGTSTP) stopped us inside the
     * syscall: park before any user code runs again (M16). */
    signal_park_if_stopped();
    int sig = pick_signal(t, 0);
    if (!sig)
        return;
    if (sig_action(t, sig) == 2) {
        /* Stop signal that was blocked, now unblocked. */
        uint64_t fl = hal_read_rflags();
        hal_cli();
        stop_process(t, sig);
        if (fl & (1ULL << 9))
            hal_sti();
        signal_park_if_stopped();
        return; /* resumed by SIGCONT: syscall returns normally */
    }
    if (sig_action(t, sig) != 3) {
        /* Fatal default. */
        t->exit_signal = sig;
        task_exit(128 + sig);
    }
    sig_ctx_t ctx = {
        .rax = f->rax, .rbx = f->rbx, .rcx = f->rcx, .rdx = f->rdx,
        .rsi = f->rsi, .rdi = f->rdi, .rbp = f->rbp, .r8 = f->r8,
        .r9 = f->r9, .r10 = f->r10, .r11 = f->r11, .r12 = f->r12,
        .r13 = f->r13, .r14 = f->r14, .r15 = f->r15,
        .rip = f->rcx, .rflags = f->r11, .rsp = f->user_rsp,
    };
    uint64_t handler = task_proc(t)->sigactions[sig].handler;
    uint64_t sp = build_sigframe(t, sig, &ctx, 0, 0);
    if (!sp) {
        t->exit_signal = 11;
        task_exit(128 + 11);
    }
    f->rdi = (uint64_t)sig;
    f->rsi = sp + SIGINFO_OFF;
    f->rdx = sp + UCONTEXT_OFF;
    f->rcx = handler;
    f->user_rsp = sp;
    f->r11 = (ctx.rflags & ~0x40100ULL) | 0x202ULL; /* IF on, TF+AC off */
}

int signal_deliver_regs(regs_t *r, int forced_sig)
{
    task_t *t = task_current();
    if (!t->is_user || t->personality != PERSONALITY_LINUX)
        return 0;
    int sig = pick_signal(t, forced_sig);
    if (!sig)
        return 0;
    if (sig_action(t, sig) == 2) {
        /* IRQ boundary cannot park; requeue and let the tick /
         * syscall boundary stop the process (M16). */
        t->pending_signals |= 1ULL << (sig - 1);
        return 0;
    }
    if (sig_action(t, sig) != 3)
        return 0; /* caller terminates with the default action */
    sig_ctx_t ctx = {
        .rax = r->rax, .rbx = r->rbx, .rcx = r->rcx, .rdx = r->rdx,
        .rsi = r->rsi, .rdi = r->rdi, .rbp = r->rbp, .r8 = r->r8,
        .r9 = r->r9, .r10 = r->r10, .r11 = r->r11, .r12 = r->r12,
        .r13 = r->r13, .r14 = r->r14, .r15 = r->r15,
        .rip = r->rip, .rflags = r->rflags, .rsp = r->rsp,
    };
    uint64_t handler = task_proc(t)->sigactions[sig].handler;
    uint64_t fault = (sig == 11) ? hal_read_cr2() : 0;
    uint64_t sp = build_sigframe(t, sig, &ctx, sig == 11 ? 1 : 0, fault);
    if (!sp)
        return 0;
    r->rdi = (uint64_t)sig;
    r->rsi = sp + SIGINFO_OFF;
    r->rdx = sp + UCONTEXT_OFF;
    r->rip = handler;
    r->rsp = sp;
    r->rflags = (ctx.rflags & ~0x40100ULL) | 0x202ULL;
    return 1;
}

int64_t signal_sigreturn(syscall_frame_t *f)
{
    task_t *t = task_current();
    /* On entry rsp points at siginfo (pretcode was popped by
     * the handler's ret into the restorer). */
    uint64_t uc = f->user_rsp + (UCONTEXT_OFF - SIGINFO_OFF);
    uint8_t buf[424];
    if (copy_from_user(buf, uc, sizeof(buf)) != 0)
        return -TUSHI_EFAULT;
    uint64_t gregs[23];
    memcpy(gregs, buf + 40, sizeof(gregs));
    uint64_t rip = gregs[16], rsp = gregs[15], rflags = gregs[17];
    if (!tushi_user_range_ok(rip, 1) || !tushi_user_range_ok(rsp, 1))
        return -TUSHI_EFAULT;
    uint64_t mask;
    memcpy(&mask, buf + 296, 8);
    t->blocked_signals = mask & ~SIG_UNBLOCKABLE;
    /* Restore the alternate signal stack from uc_stack
     * (Linux rt_sigreturn semantics). A zeroed/disabled
     * uc_stack disables it; an implausible one (size below
     * MINSIGSTKSZ, unmapped sp) keeps the current setting
     * rather than installing a stack that would fault. */
    {
        uint64_t uc_sp, uc_size;
        int32_t uc_flags;
        memcpy(&uc_sp, buf + 16, 8);
        memcpy(&uc_flags, buf + 24, 4);
        memcpy(&uc_size, buf + 32, 8);
        if ((uc_flags & SS_DISABLE_) || !uc_sp || !uc_size) {
            t->altstack_sp = 0;
            t->altstack_size = 0;
        } else if (uc_size >= 2048 &&
                   tushi_user_range_ok(uc_sp, 1) &&
                   uc_sp + uc_size > uc_sp) {
            t->altstack_sp = uc_sp;
            t->altstack_size = uc_size;
        }
    }
    f->r8 = gregs[0]; f->r9 = gregs[1]; f->r10 = gregs[2];
    f->r11 = (rflags & ~0x40100ULL) | 0x202ULL;
    f->r12 = gregs[4]; f->r13 = gregs[5]; f->r14 = gregs[6];
    f->r15 = gregs[7]; f->rdi = gregs[8]; f->rsi = gregs[9];
    f->rbp = gregs[10]; f->rbx = gregs[11]; f->rdx = gregs[12];
    f->rcx = rip;
    f->user_rsp = rsp;
    return (int64_t)gregs[13]; /* restored rax */
}

void signal_tick(task_t *t, int is_current)
{
    if (!t->is_user || t->state == TASK_FREE ||
        t->state == TASK_ZOMBIE || t->state == TASK_REAPING)
        return;
    if (t->group_exit_pending) {
        /* Never force-terminate a task inside a syscall: it may
         * hold a kernel mutex, and a zombie mutex owner wedges
         * every later locker. Wake sleepers so their blocking
         * loop returns and the syscall-return boundary exits. */
        if (t->in_kernel) {
            if (t->state == TASK_SLEEPING)
                t->state = TASK_RUNNABLE;
            return;
        }
        if (is_current) {
            irq_eoi_tick();
            t->exit_signal = 0;
            task_exit(t->group_exit_code);
        }
        if (t->state == TASK_RUNNABLE || t->state == TASK_SLEEPING)
            task_force_terminate(t, 0, t->group_exit_code);
        return;
    }
    if (t->personality != PERSONALITY_LINUX)
        return;
    /* ITIMER_REAL is per-process (review M13 M2): the first
     * thread of the group scanned after expiry rearms/disarms
     * it and queues SIGALRM on a thread that does not block it
     * (the leader if every thread blocks it, so it stays
     * pending process-wide until unblocked). */
    {
        process_t *proc = task_proc(t);
        if (proc && proc->itimer_deadline &&
            pit_ticks() >= proc->itimer_deadline) {
            proc->itimer_deadline = proc->itimer_interval
                ? pit_ticks() + proc->itimer_interval : 0;
            task_t *target = NULL;
            for (int i = 0; i < TASK_MAX; i++) {
                task_t *o = task_by_index(i);
                if (!o || o->proc != proc || !o->is_user ||
                    o->state == TASK_ZOMBIE ||
                    o->state == TASK_REAPING)
                    continue;
                if (!target)
                    target = o;
                if (!(o->blocked_signals & (1ULL << (14 - 1)))) {
                    target = o;
                    break;
                }
            }
            if (target) {
                target->pending_signals |= 1ULL << (14 - 1);
                if (target->state == TASK_SLEEPING &&
                    signal_deliverable(target))
                    target->state = TASK_RUNNABLE;
            }
        }
    }
    uint64_t pending = t->pending_signals & ~t->blocked_signals;
    pending |= t->pending_signals & SIG_UNBLOCKABLE;
    if (t->stopped) {
        /* Only SIGKILL acts on a stopped process (its send
         * already cleared stopped, so this is belt-and-braces);
         * everything else stays pending until SIGCONT (M16). */
        if (!(pending & (1ULL << (SIGKILL_ - 1))))
            return;
        pending = 1ULL << (SIGKILL_ - 1);
    }
    for (int sig = 1; sig <= 31; sig++) {
        if (!(pending & (1ULL << (sig - 1))))
            continue;
        int a = sig_action(t, sig);
        if (a == 1)
            continue; /* ignored */
        if (a == 2) {
            /* Blocked stop signal, now unblocked: stop the
             * process here (tick context, cli held by IRQ).
             * A current task is scheduled away by sched_tick;
             * an in-kernel task freezes in its blocking loop
             * and resumes there on SIGCONT. */
            t->pending_signals &= ~(1ULL << (sig - 1));
            stop_process(t, sig);
            return;
        }
        if (a == 3) {
            if (t->state == TASK_SLEEPING)
                t->state = TASK_RUNNABLE; /* EINTR path delivers */
            return;
        }
        /* Fatal default. Same in-kernel rule as group exit:
         * defer to the syscall-return boundary, wake sleepers. */
        if (t->in_kernel) {
            if (t->state == TASK_SLEEPING)
                t->state = TASK_RUNNABLE;
            return;
        }
        if (is_current) {
            irq_eoi_tick();
            t->exit_signal = sig;
            task_exit(128 + sig);
        }
        if (t->state == TASK_RUNNABLE || t->state == TASK_SLEEPING)
            task_force_terminate(t, sig, 128 + sig);
        return;
    }
}

int signal_irq_current_pid(void)
{
    task_t *t = task_current();
    return (t && t->is_user && t->personality == PERSONALITY_LINUX)
               ? t->id : 0;
}

void signal_irq_deliver(regs_t *r, int pid_before)
{
    if (!pid_before || (r->cs & 3) != 3)
        return;
    task_t *t = task_current();
    if (!t || t->id != pid_before)
        return; /* preempted: deliver on a later boundary */
    signal_deliver_regs(r, 0);
}

/* ---------------- futex ---------------- */

#define FUTEX_MAX 64
typedef struct {
    int used;
    process_t *proc; /* NULL = process-shared: keyed by the
                        physical frame+offset instead (M16), so
                        two processes mapping the same shared
                        page at different VAs meet here */
    uint64_t addr;   /* user VA (private) or phys addr (shared) */
    uint64_t gen;
    int waiters;
} futex_t;
static futex_t g_futex[FUTEX_MAX];

static futex_t *futex_find(process_t *p, uint64_t addr, int create)
{
    futex_t *free_slot = NULL;
    for (int i = 0; i < FUTEX_MAX; i++) {
        if (g_futex[i].used && g_futex[i].proc == p &&
            g_futex[i].addr == addr)
            return &g_futex[i];
        if (!g_futex[i].used && !free_slot)
            free_slot = &g_futex[i];
    }
    if (!create || !free_slot)
        return NULL;
    free_slot->used = 1;
    free_slot->proc = p;
    free_slot->addr = addr;
    free_slot->gen = 0;
    free_slot->waiters = 0;
    return free_slot;
}

/* Resolve the futex key: private = (process, VA), shared =
 * (NULL, physical address of the word) so waiters/wakers in
 * different processes on the same shared page meet (M16).
 * 0 ok, negative TUSHI_E* otherwise. */
static int futex_key(task_t *t, uint64_t user_addr, int shared,
                     process_t **proc_out, uint64_t *key_out)
{
    process_t *p = task_proc(t);
    if (!p || (user_addr & 3))
        return -TUSHI_EINVAL;
    if (!shared) {
        *proc_out = p;
        *key_out = user_addr;
        return 0;
    }
    uint64_t phys = process_user_phys(user_addr);
    if (!phys)
        return -TUSHI_EFAULT;
    *proc_out = NULL;
    *key_out = phys;
    return 0;
}

int64_t futex_wait(uint64_t user_addr, uint32_t expected,
                   uint64_t timeout_ticks, int shared)
{
    task_t *t = task_current();
    process_t *p;
    uint64_t key;
    int krc = futex_key(t, user_addr, shared, &p, &key);
    if (krc != 0)
        return krc;
    uint32_t val;
    if (copy_from_user(&val, user_addr, 4) != 0)
        return -TUSHI_EFAULT;
    if (val != expected)
        return -TUSHI_EAGAIN;
    uint64_t fl = hal_read_rflags();
    hal_cli();
    /* Re-check under cli (review): between the first check and
     * registering as a waiter, another thread could store a new
     * value and FUTEX_WAKE with no waiter registered yet; the
     * wake would be lost and this wait would sleep forever.
     * Tasks run only on the BSP, so cli makes check+register
     * atomic against other tasks. */
    if (copy_from_user(&val, user_addr, 4) != 0 || val != expected) {
        if (fl & (1ULL << 9))
            hal_sti();
        return -TUSHI_EAGAIN;
    }
    futex_t *fx = futex_find(p, key, 1);
    if (!fx) {
        if (fl & (1ULL << 9))
            hal_sti();
        return -TUSHI_ENOMEM;
    }
    fx->waiters++;
    uint64_t gen = fx->gen;
    if (fl & (1ULL << 9))
        hal_sti();
    uint64_t deadline = timeout_ticks == UINT64_MAX
                            ? UINT64_MAX
                            : pit_ticks() + timeout_ticks;
    int64_t rc;
    for (;;) {
        if (fx->gen != gen) {
            rc = 0;
            break;
        }
        if (pit_ticks() >= deadline) {
            rc = 1; /* timeout, mapped to ETIMEDOUT by caller */
            break;
        }
        if (signal_deliverable(t)) {
            rc = -TUSHI_EINTR;
            break;
        }
        task_sleep(1);
    }
    fl = hal_read_rflags();
    hal_cli();
    if (--fx->waiters <= 0)
        fx->used = 0;
    if (fl & (1ULL << 9))
        hal_sti();
    return rc;
}

void futex_wake_process(process_t *p, uint64_t user_addr, int count)
{
    (void)count;
    /* clear_tid wake: userspace may wait with the private or
     * the shared futex key (glibc join vs musl join differ),
     * so wake both keys for the same word (M16). */
    uint64_t phys = process_phys_of(p, user_addr);
    uint64_t fl = hal_read_rflags();
    hal_cli();
    futex_t *fx = futex_find(p, user_addr, 0);
    if (fx)
        fx->gen++;
    if (phys) {
        fx = futex_find(NULL, phys, 0);
        if (fx)
            fx->gen++;
    }
    if (fl & (1ULL << 9))
        hal_sti();
}

int64_t futex_wake(uint64_t user_addr, int count, int shared)
{
    task_t *t = task_current();
    process_t *p;
    uint64_t key;
    int krc = futex_key(t, user_addr, shared, &p, &key);
    if (krc != 0)
        return krc;
    uint64_t fl = hal_read_rflags();
    hal_cli();
    futex_t *fx = futex_find(p, key, 0);
    int woken = 0;
    if (fx && fx->waiters > 0) {
        fx->gen++;
        woken = fx->waiters < count ? fx->waiters : count;
    }
    if (fl & (1ULL << 9))
        hal_sti();
    return woken;
}
