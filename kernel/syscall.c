/* Syscall dispatch (M3 native, M5 spawn/mmap, M6 Linux layer).
 * Native ABI: tushi/syscall.h (ADR-007). Linux personality tasks
 * speak the Linux x86-64 syscall ABI, translated here onto the
 * same VFS/process machinery; unsupported numbers return -ENOSYS.
 * Windows personality tasks use native syscalls from our
 * kernel32.dll, so they share the native dispatch. */
#include <stddef.h>
#include "syscall.h"
#include "kernel.h"
#include "sched.h"
#include "process.h"
#include "hal.h"
#include "idt.h"
#include "pic.h"
#include "log.h"
#include "serial.h"
#include "pit.h"
#include "tushi/syscall.h"
#include "vfs.h"
#include "display.h"
#include "net.h"
#include "block.h"
#include "cred.h"
#include "hwinfo.h"
#include "compat.h"
#include "ipc_sock.h"
#include "path_resolve.h"
#include "tushifs.h" /* statfs geometry (SWARM2 track E) */

/* Frame built by syscall_entry (arch/x86_64/switch.S); the type
 * lives in compat.h so signal delivery can rewrite it. */
_Static_assert(offsetof(syscall_frame_t, rax) == 12 * 8, "frame rax");
_Static_assert(sizeof(syscall_frame_t) == 16 * 8, "frame size");

struct {
    uint64_t kernel_rsp;
    uint64_t user_rsp_scratch;
} __attribute__((aligned(16))) g_percpu;

#define MSR_STAR 0xC0000081u
#define MSR_LSTAR 0xC0000082u
#define MSR_SFMASK 0xC0000084u
#define MSR_FS_BASE 0xC0000100u
#define MSR_GS_BASE 0xC0000101u
#define MSR_KERNEL_GS_BASE 0xC0000102u
#define EFER_SCE (1ULL << 0)

static void serial_irq(regs_t *r)
{
    (void)r;
    serial_irq_handler(NULL);
}

void syscall_init(uint64_t init_kernel_rsp)
{
    g_percpu.kernel_rsp = init_kernel_rsp;
    hal_wrmsr(MSR_KERNEL_GS_BASE, 0);
    hal_wrmsr(MSR_GS_BASE, 0);
    hal_wrmsr(MSR_FS_BASE, 0);
    hal_wrmsr(MSR_STAR, (0x10ULL << 48) | (0x08ULL << 32));
    hal_wrmsr(MSR_LSTAR, (uint64_t)(uintptr_t)syscall_entry);
    hal_wrmsr(MSR_SFMASK, 0x700);
    hal_wrmsr(HAL_MSR_EFER, hal_rdmsr(HAL_MSR_EFER) | EFER_SCE);
    /* Serial RX for stdin (M5): IRQ4 into the ring buffer. */
    irq_register(4, serial_irq);
    serial_rx_enable();
    irq_unmask(4);
    klog(LOG_INFO, "syscall", "SYSCALL/SYSRET enabled, serial RX on");
}

void syscall_set_kernel_stack(uint64_t rsp)
{
    g_percpu.kernel_rsp = rsp;
}

void console_write(const char *buf, uint64_t len)
{
    serial_lock();
    for (uint64_t i = 0; i < len; i++) {
        if (buf[i] == '\n')
            serial_putc('\r');
        serial_putc(buf[i]);
    }
    serial_unlock();
}

/* fd-object routing (M11 fase 5): console, pipes and files
 * share one table; compat.c owns the per-kind behaviour. */
static int64_t sys_write(uint64_t fd, uint64_t user_buf, uint64_t len)
{
    if (fd > 0x7fffffffULL)
        return -TUSHI_EBADF;
    return fd_write(task_current(), (int)fd, user_buf, len);
}

static int64_t sys_read(uint64_t fd, uint64_t user_buf, uint64_t len)
{
    if (fd > 0x7fffffffULL)
        return -TUSHI_EBADF;
    return fd_read(task_current(), (int)fd, user_buf, len);
}

/* ---- Wayland subset transport (SWARM track F, docs/WAYLAND.md) ----
 * Reconciled with track D: the client socket is an ordinary
 * AF_UNIX stream socket from the generic IPC stack (ipc_sock.c)
 * connected to a real bind/listen socket file at
 * WL_DISPLAY_PATH. The listener and the accepted server endpoint
 * are kernel-owned (ipc_kernel_* in ipc_sock.h) because the
 * display server is a native-personality app: a kernel bridge
 * pumps stream bytes between the server endpoint and the
 * desktop's native IPC mailbox as wl_frag_t fragments, and
 * translates SCM_RIGHTS passing into fragment fd tokens:
 * client->desktop a memfd (native shm id) or a pipe end
 * (clipboard receive, pin reference held); desktop->client a
 * granted shm object (keymap, installed as a memfd slot) or
 * the same pipe end back (clipboard send), delivered as
 * recvmsg ancillary data. Generic fd passing elsewhere stays
 * EINVAL. memfd itself is over native shm; its fd
 * slot encoding is its own range (FD_MEMFD_BASE, disjoint from
 * console/pipe/IPC), so generic fd ops fail EBADF instead of
 * corrupting another object; every supported memfd op is
 * intercepted in the Linux dispatch.
 * Fragment layout must match compositor/wayland.h. */
#define WL_FRAG_MAGIC 0x574c4652u
#define WL_FRAG_FLAG_CLOSE 1u
#define WL_FRAG_FLAG_FD_SHM 2u
#define WL_FRAG_FLAG_FD_PIPE 4u
/* fd token kinds, matching compositor/wayland.h. */
#define WL_FD_KIND_SHM 1
#define WL_FD_KIND_PIPE 2
typedef struct {
    uint32_t magic;
    uint32_t flags;
    int32_t shm_id;
    uint32_t len;
    uint8_t data[40];
} wl_frag_t;
_Static_assert(sizeof(wl_frag_t) == TUSHI_IPC_DATA_MAX, "wl frag");
#define WL_DISPLAY_PATH "/run/user/1000/wayland-0"
#define WL_BRIDGE_MAX 4

#define WL_MEMFD_MAX 8
typedef struct {
    int used;
    int refs;
    int owner_tgid;
    void *owner_proc;
    int64_t shm_id; /* 0 = not ftruncate-allocated yet */
    int granted;    /* server->client SCM_RIGHTS (keymap): the
                       shm object is owned by the desktop, this
                       slot holds a sys_shm_ref reference */
    uint64_t size;
    uint64_t map_addr; /* client VA of the shm mapping, 0 = none */
    uint64_t offset;   /* read/write position */
} wl_memfd_t;
static wl_memfd_t g_wl_memfds[WL_MEMFD_MAX];

typedef struct {
    int used;
    int server_encoded; /* kernel-owned IPC socket endpoint */
    int client_tgid;
    void *client_proc;
    int desktop_pid;
    /* SCM_RIGHTS fds from the client awaiting a fragment:
     * id = shm object id (kind SHM) or encoded pipe fd (kind
     * PIPE, reference held from the sendmsg pin). */
    struct { int32_t id; int kind; } fd_q[4];
    int fd_head, fd_count;
    /* SCM_RIGHTS fds for the client awaiting its recvmsg:
     * encoded fd value to install (memfd slot or pipe). */
    struct { int encoded; int kind; } anc_q[4];
    int anc_head, anc_count;
    wl_frag_t stash; /* one fragment the mailbox would not take */
    int stash_valid;
    int close_sent;
} wl_bridge_t;
static wl_bridge_t g_wl_bridge[WL_BRIDGE_MAX];
static int g_wl_listener; /* encoded listener, 0 = none */
static int g_wl_listener_desktop;
static mutex_t g_wl_mutex;

#define FD_MEMFD_BASE (-20000)
#define WL_MEMFD_ENCODE(i) (FD_MEMFD_BASE - (i))
static int wl_memfd_index(int encoded)
{
    int idx = FD_MEMFD_BASE - encoded;
    return idx >= 0 && idx < WL_MEMFD_MAX ? idx : -1;
}
/* Desktop -> client fragments arrive through the native IPC send
 * path; route them into the bridged socket. Defined with the
 * rest of the Wayland kernel code below. Returns 1 if handled
 * (rc set), 0 to fall through to the mailbox. */
static int wl_ipc_intercept(task_t *dst, const uint8_t *data,
                            uint64_t len, int64_t *rc_out);
/* Socket -> desktop mailbox pump; driven by client sends and by
 * the desktop's mailbox recv so neither side can stall the
 * other. Defined below. */
static void wl_bridge_pump(void);

static int64_t sys_ipc_send(uint64_t pid, uint64_t user_buf, uint64_t len)
{
    if (len > TUSHI_IPC_DATA_MAX)
        return -TUSHI_EINVAL;
    if (pid == 0 || pid > 0x7fffffffULL)
        return -TUSHI_ESRCH;
    task_t *dst = task_by_pid((int)pid);
    if (!dst || !dst->is_user || dst->state == TASK_ZOMBIE)
        return -TUSHI_ESRCH;
    tushi_ipc_msg_t msg;
    memset(&msg, 0, sizeof(msg));
    msg.sender = task_current()->id;
    msg.len = len;
    if (len && copy_from_user(msg.data, user_buf, len) != 0)
        return -TUSHI_EFAULT;
    {
        int64_t wrc;
        if (wl_ipc_intercept(dst, msg.data, len, &wrc))
            return wrc;
    }
    for (;;) {
        uint64_t flags = hal_read_rflags();
        hal_cli();
        /* Review: keep the original task slot and verify its
         * identity; re-resolving by pid could deliver to a new
         * process that reused the pid while we were blocked. */
        if (dst->id != (int)pid || !dst->is_user ||
            dst->state == TASK_ZOMBIE ||
            dst->state == TASK_REAPING) {
            if (flags & (1ULL << 9))
                hal_sti();
            return -TUSHI_ESRCH;
        }
        if (ipc_ring_push(&dst->mailbox, &msg) == 0) {
            task_wake_one(&dst->ipc_recv_waiters);
            if (flags & (1ULL << 9))
                hal_sti();
            return 0;
        }
        task_block_on(&dst->ipc_send_waiters);
        if (flags & (1ULL << 9))
            hal_sti();
    }
}

static int64_t sys_ipc_trysend(uint64_t pid, uint64_t user_buf,
                               uint64_t len)
{
    if (len > TUSHI_IPC_DATA_MAX)
        return -TUSHI_EINVAL;
    if (pid == 0 || pid > 0x7fffffffULL)
        return -TUSHI_ESRCH;
    task_t *dst = task_by_pid((int)pid);
    if (!dst || !dst->is_user || dst->state == TASK_ZOMBIE)
        return -TUSHI_ESRCH;
    tushi_ipc_msg_t msg;
    memset(&msg, 0, sizeof(msg));
    msg.sender = task_current()->id;
    msg.len = len;
    if (len && copy_from_user(msg.data, user_buf, len) != 0)
        return -TUSHI_EFAULT;
    {
        int64_t wrc;
        if (wl_ipc_intercept(dst, msg.data, len, &wrc))
            return wrc;
    }
    uint64_t flags = hal_read_rflags();
    hal_cli();
    int64_t rc;
    if (dst->id != (int)pid || !dst->is_user ||
        dst->state == TASK_ZOMBIE || dst->state == TASK_REAPING)
        rc = -TUSHI_ESRCH;
    else if (ipc_ring_push(&dst->mailbox, &msg) == 0) {
        task_wake_one(&dst->ipc_recv_waiters);
        rc = 0;
    } else
        rc = -TUSHI_EAGAIN;
    if (flags & (1ULL << 9))
        hal_sti();
    return rc;
}

static int64_t sys_ipc_recv_tmo(uint64_t user_buf, uint64_t timeout,
                                int wait_forever)
{
    if (!user_range_writable(user_buf, TUSHI_IPC_MSG_SIZE))
        return -TUSHI_EFAULT;
    if (timeout > 100000)
        timeout = 100000;
    uint64_t deadline = pit_ticks() + timeout;
    task_t *self = task_current();
    if (sys_fb_owner() == self->id)
        wl_bridge_pump(); /* display server: drain client sockets */
    for (;;) {
        uint64_t flags = hal_read_rflags();
        hal_cli();
        tushi_ipc_msg_t msg;
        if (ipc_ring_pop(&self->mailbox, &msg) == 0) {
            task_wake_one(&self->ipc_send_waiters);
            if (flags & (1ULL << 9))
                hal_sti();
            if (copy_to_user(user_buf, &msg, sizeof(msg)) != 0)
                return -TUSHI_EFAULT;
            return msg.sender;
        }
        if (!wait_forever && pit_ticks() >= deadline) {
            if (flags & (1ULL << 9))
                hal_sti();
            return 0; /* timeout, no message */
        }
        if (wait_forever) {
            task_block_on(&self->ipc_recv_waiters);
            if (flags & (1ULL << 9))
                hal_sti();
        } else {
            if (flags & (1ULL << 9))
                hal_sti();
            task_sleep(1);
        }
    }
}
static int64_t sys_ipc_recv(uint64_t user_buf)
{
    return sys_ipc_recv_tmo(user_buf, 0, 1);
}

static cred_t current_cred(void)
{
    task_t *t = task_current();
    cred_t c = {t->uid, t->gid, t->caps};
    return c;
}

/* Spawn: path + argv blob (NUL-separated, empty-string terminated).
 * Plain spawn inherits uid/gid and NO capabilities. SPAWN_EX takes
 * explicit child credentials, validated by cred_spawn_allowed:
 * only a root parent may change uid/gid or grant capabilities. */
static int64_t sys_spawn_ex(uint64_t user_path, uint64_t user_blob,
                            uint64_t blob_len, uint64_t user_cred)
{
    if (blob_len > TUSHI_SPAWN_BLOB_MAX)
        return -TUSHI_EINVAL;
    char path[128];
    uint64_t i = 0;
    for (; i < sizeof(path) - 1; i++) {
        char c;
        if (copy_from_user(&c, user_path + i, 1) != 0)
            return -TUSHI_EFAULT;
        path[i] = c;
        if (c == '\0')
            break;
    }
    if (i == 0 || i == sizeof(path) - 1)
        return -TUSHI_EINVAL;
    char blob[TUSHI_SPAWN_BLOB_MAX];
    if (blob_len &&
        copy_from_user(blob, user_blob, blob_len) != 0)
        return -TUSHI_EFAULT;
    const char *argv[TUSHI_SPAWN_ARGC_MAX];
    int argc = 0;
    uint64_t pos = 0;
    while (pos < blob_len && argc < TUSHI_SPAWN_ARGC_MAX) {
        if (blob[pos] == '\0')
            break; /* empty string terminates */
        argv[argc++] = blob + pos;
        while (pos < blob_len && blob[pos] != '\0')
            pos++;
        if (pos >= blob_len)
            return -TUSHI_EINVAL; /* unterminated string */
        pos++; /* skip NUL */
    }
    task_t *t = task_current();
    cred_t parent = current_cred();
    cred_t child = {parent.uid, parent.gid, 0};
    if (user_cred) {
        tushi_spawn_cred_t sc;
        if (copy_from_user(&sc, user_cred, sizeof(sc)) != 0)
            return -TUSHI_EFAULT;
        if (sc.reserved != 0 || sc.uid > TUSHI_ID_MAX ||
            sc.gid > TUSHI_ID_MAX)
            return -TUSHI_EINVAL;
        child.uid = (int)sc.uid;
        child.gid = (int)sc.gid;
        child.caps = sc.caps;
    }
    if (!cred_spawn_allowed(&parent, &child))
        return -TUSHI_EPERM;
    if (t->no_new_privs && child.caps != 0)
        return -TUSHI_EPERM; /* NO_NEW_PRIVS: no cap grants */
    spawn_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.path = path;
    opts.argc = argc;
    opts.argv = argv;
    opts.uid = child.uid;
    opts.gid = child.gid;
    opts.caps = child.caps;
    opts.parent_pid = t->id;
    return process_spawn(&opts);
}
static int64_t sys_spawn(uint64_t user_path, uint64_t user_blob,
                         uint64_t blob_len)
{
    return sys_spawn_ex(user_path, user_blob, blob_len, 0);
}

static int64_t sys_wait(uint64_t pid, uint64_t user_status)
{
    if (pid == 0 || pid > 0x7fffffffULL)
        return -TUSHI_ESRCH;
    if (user_status && !user_range_writable(user_status, 4))
        return -TUSHI_EFAULT;
    task_t *t = task_current();
    task_t *child = task_by_pid((int)pid);
    if (!child || child->parent_pid != t->id)
        return -TUSHI_ESRCH;
    int code = 0;
    if (task_wait((int)pid, &code) != 0)
        return -TUSHI_ESRCH;
    if (user_status) {
        int32_t st = code;
        if (copy_to_user(user_status, &st, sizeof(st)) != 0)
            return -TUSHI_EFAULT;
    }
    return 0;
}

static int64_t sys_wait_nohang(uint64_t pid, uint64_t user_status)
{
    if (pid == 0 || pid > 0x7fffffffULL)
        return -TUSHI_ESRCH;
    if (user_status && !user_range_writable(user_status, 4))
        return -TUSHI_EFAULT;
    task_t *t = task_current();
    task_t *child = task_by_pid((int)pid);
    if (!child || child->parent_pid != t->id)
        return -TUSHI_ESRCH;
    int code = 0;
    int rc = task_wait_nohang((int)pid, &code);
    if (rc < 0)
        return -TUSHI_ESRCH;
    if (rc == 1 && user_status) {
        int32_t st = code;
        if (copy_to_user(user_status, &st, sizeof(st)) != 0)
            return -TUSHI_EFAULT;
    }
    return rc;
}

/* ---------------- Linux personality (M6 + M11 fase 5) ----------------
 * Translation onto native machinery. Errors are real Linux errno
 * values, negated. Anything not implemented returns -ENOSYS,
 * never fake success. See docs/COMPAT-LINUX.md for the table. */
#define L_EPERM 1
#define L_ENOENT 2
#define L_ESRCH 3
#define L_EINTR 4
#define L_EIO 5
#define L_ENXIO 6
#define L_EBADF 9
#define L_ECHILD 10
#define L_EAGAIN 11
#define L_ENOMEM 12
#define L_EACCES 13
#define L_EFAULT 14
#define L_EEXIST 17
#define L_ENOTDIR 20
#define L_EISDIR 21
#define L_EINVAL 22
#define L_ENOSPC 28
#define L_ESPIPE 29
#define L_EROFS 30
#define L_EPIPE 32
#define L_ENOSYS 38
#define L_ENOTEMPTY 39
#define L_ENOTTY 25
#define L_ETIMEDOUT 110
#define L_ENAMETOOLONG 36
#define L_EMFILE 24
#define L_ELOOP 40
#define L_EOPNOTSUPP 95

static int64_t linux_err(int64_t native_ret)
{
    if (native_ret >= 0)
        return native_ret;
    switch (-native_ret) {
    case TUSHI_EINVAL: return -L_EINVAL;
    case TUSHI_EFAULT: return -L_EFAULT;
    case TUSHI_ENOSYS: return -L_ENOSYS;
    case TUSHI_ESRCH: return -L_ESRCH;
    case TUSHI_ENOENT: return -L_ENOENT;
    case TUSHI_EEXIST: return -L_EEXIST;
    case TUSHI_ENOSPC: return -L_ENOSPC;
    case TUSHI_EBADF: return -L_EBADF;
    case TUSHI_EISDIR: return -L_EISDIR;
    case TUSHI_ENOTDIR: return -L_ENOTDIR;
    case TUSHI_EIO: return -L_EIO;
    case TUSHI_ENOMEM: return -L_ENOMEM;
    case TUSHI_ENOTEMPTY: return -L_ENOTEMPTY;
    case TUSHI_EROFS: return -L_EROFS;
    case TUSHI_EACCES: return -L_EACCES;
    case TUSHI_ENOEXEC: return -8; /* ENOEXEC */
    case TUSHI_EPERM: return -L_EPERM;
    case TUSHI_ENOTTY: return -L_ENOTTY;
    case TUSHI_EAGAIN: return -L_EAGAIN;
    case TUSHI_EPIPE: return -L_EPIPE;
    case TUSHI_EINTR: return -L_EINTR;
    case TUSHI_ESPIPE: return -L_ESPIPE;
    case TUSHI_EMFILE: return -L_EMFILE;
    case TUSHI_ELOOP: return -L_ELOOP;
    case TUSHI_ENODEV: return -19; /* ENODEV */
    default: return -L_EIO;
    }
}

/* POSIX byte-range locks for fcntl F_GETLK/F_SETLK/F_SETLKW
 * (swarm track E, guided by real SQLite: its unix VFS locks
 * with fcntl and got ENOSYS, so no database could open).
 * Owner is the thread-group id, key is the TushiFS inode.
 * Declared simplifications vs Linux: locks are reaped lazily
 * when the owner process is gone (closing an fd while staying
 * alive does not release early; SQLite unlocks explicitly
 * before close), overlapping own locks are replaced whole
 * (no range splitting), no deadlock detection, F_SETLKW
 * polls per tick and wakes on a pending unblocked signal.
 * Inode reuse after unlink+recreate can alias a live owner's
 * lock onto the new file (no generation in tushi_stat_t). */
#define L_ENOLCK 37
struct linux_flock {
    int16_t l_type;
    int16_t l_whence;
    int32_t pad0;
    int64_t l_start;
    int64_t l_len;
    int32_t l_pid;
    int32_t pad1;
};
_Static_assert(sizeof(struct linux_flock) == 32, "flock size");
#define FLOCK_MAX 64
static struct {
    uint64_t inode;
    int owner; /* tgid, 0 = free slot */
    int16_t type; /* 0=F_RDLCK 1=F_WRLCK */
    uint64_t start, end; /* [start,end), end=~0 = to EOF+ */
} g_flocks[FLOCK_MAX];
static spinlock_t g_flock_lock;

static int flock_overlap(uint64_t as, uint64_t ae,
                         uint64_t bs, uint64_t be)
{
    return as < be && bs < ae;
}

/* Caller holds g_flock_lock. Drop locks of dead owners. */
static void flock_reap_locked(void)
{
    for (int i = 0; i < FLOCK_MAX; i++) {
        if (!g_flocks[i].owner)
            continue;
        task_t *o = task_by_pid(g_flocks[i].owner);
        if (!o || o->state == TASK_ZOMBIE)
            g_flocks[i].owner = 0;
    }
}

/* One attempt. Returns 0, -L_EAGAIN (conflict, *conflict set
 * when non-NULL), or -L_ENOLCK. */
static int flock_try(int tgid, uint64_t inode, int16_t type,
                     uint64_t start, uint64_t end,
                     struct linux_flock *conflict, int apply)
{
    uint64_t fl = spin_lock_irqsave(&g_flock_lock);
    flock_reap_locked();
    for (int i = 0; i < FLOCK_MAX; i++) {
        if (!g_flocks[i].owner || g_flocks[i].inode != inode ||
            g_flocks[i].owner == tgid)
            continue;
        if ((type == 1 || g_flocks[i].type == 1) &&
            flock_overlap(start, end, g_flocks[i].start,
                          g_flocks[i].end)) {
            if (conflict) {
                memset(conflict, 0, sizeof(*conflict));
                conflict->l_type = g_flocks[i].type;
                conflict->l_whence = 0;
                conflict->l_start = (int64_t)g_flocks[i].start;
                conflict->l_len =
                    g_flocks[i].end == ~(uint64_t)0
                        ? 0
                        : (int64_t)(g_flocks[i].end -
                                    g_flocks[i].start);
                conflict->l_pid = g_flocks[i].owner;
            }
            spin_unlock_irqrestore(&g_flock_lock, fl);
            return -L_EAGAIN;
        }
    }
    if (!apply) { /* F_GETLK probe: no state change */
        spin_unlock_irqrestore(&g_flock_lock, fl);
        return 0;
    }
    if (type == 2) { /* F_UNLCK: drop own overlapping */
        for (int i = 0; i < FLOCK_MAX; i++)
            if (g_flocks[i].owner == tgid &&
                g_flocks[i].inode == inode &&
                flock_overlap(start, end, g_flocks[i].start,
                              g_flocks[i].end))
                g_flocks[i].owner = 0;
        spin_unlock_irqrestore(&g_flock_lock, fl);
        return 0;
    }
    /* Replace own overlapping locks whole, then take a slot. */
    int slot = -1;
    for (int i = 0; i < FLOCK_MAX; i++) {
        if (g_flocks[i].owner == tgid &&
            g_flocks[i].inode == inode &&
            flock_overlap(start, end, g_flocks[i].start,
                          g_flocks[i].end))
            g_flocks[i].owner = 0;
        if (!g_flocks[i].owner && slot < 0)
            slot = i;
    }
    if (slot < 0) {
        spin_unlock_irqrestore(&g_flock_lock, fl);
        return -L_ENOLCK;
    }
    g_flocks[slot].inode = inode;
    g_flocks[slot].owner = tgid;
    g_flocks[slot].type = type;
    g_flocks[slot].start = start;
    g_flocks[slot].end = end;
    spin_unlock_irqrestore(&g_flock_lock, fl);
    return 0;
}

static int64_t linux_fcntl_lock(task_t *t, int fd, int cmd,
                                uint64_t user_flock)
{
    struct linux_flock lf;
    if (copy_from_user(&lf, user_flock, sizeof(lf)) != 0)
        return -L_EFAULT;
    if (lf.l_type < 0 || lf.l_type > 2 || lf.l_whence < 0 ||
        lf.l_whence > 2 || lf.l_len < 0)
        return -L_EINVAL;
    int v = fd_pin(t, fd, NULL);
    if (v == FD_CLOSED)
        return -L_EBADF;
    if (v < 0) { /* pipe/console: no byte-range locks */
        fd_unpin(v);
        return -L_EINVAL;
    }
    int info = vfs_fd_info_idx(v);
    tushi_stat_t st;
    int src = vfs_fstat_idx(v, &st);
    int64_t base = 0;
    if (lf.l_whence == 1)
        base = vfs_seek_idx(v, 0, 1); /* SEEK_CUR: offset */
    else if (lf.l_whence == 2)
        base = (int64_t)st.size;
    fd_unpin(v);
    if (info < 0 || src != 0)
        return -L_EBADF;
    if (st.is_dir)
        return -L_EINVAL;
    /* F_RDLCK needs a readable fd, F_WRLCK a writable one. */
    if (lf.l_type == 0 && !(info & 1))
        return -L_EBADF;
    if (lf.l_type == 1 && !(info & 2))
        return -L_EBADF;
    int64_t start = base + lf.l_start;
    if (start < 0)
        return -L_EINVAL;
    uint64_t end = lf.l_len == 0 ? ~(uint64_t)0
                                 : (uint64_t)start +
                                       (uint64_t)lf.l_len;
    if (cmd == 5) { /* F_GETLK */
        if (lf.l_type == 2)
            return -L_EINVAL;
        struct linux_flock conflict;
        int rc = flock_try(t->tgid, st.inode, lf.l_type,
                           (uint64_t)start, end, &conflict, 0);
        if (rc == -L_EAGAIN) {
            if (copy_to_user(user_flock, &conflict,
                             sizeof(conflict)) != 0)
                return -L_EFAULT;
            return 0;
        }
        if (rc != 0)
            return rc;
        lf.l_type = 2; /* no conflict, like Linux */
        if (copy_to_user(user_flock, &lf, sizeof(lf)) != 0)
            return -L_EFAULT;
        return 0;
    }
    for (;;) {
        int rc = flock_try(t->tgid, st.inode, lf.l_type,
                           (uint64_t)start, end, NULL, 1);
        if (rc != -L_EAGAIN || cmd == 6) /* F_SETLK */
            return rc;
        /* F_SETLKW: poll; a pending unblocked signal is EINTR. */
        if (t->pending_signals & ~t->blocked_signals)
            return -L_EINTR;
        task_sleep(1);
    }
}

/* Validate a user-supplied fd from the full 64-bit register
 * BEFORE any t->fds[]/t->fd_flags[] indexing (review C1):
 * fd_is_valid takes an int, so 0x100000003 truncated to a valid
 * slot and the following t->fds[a1] indexed out of bounds in
 * ring 0. Every Linux syscall taking an fd from user goes
 * through here. Returns the fd (>= 0) or -L_EBADF. */
static int linux_fd_arg(task_t *t, uint64_t arg)
{
    if (arg >= TASK_FD_MAX)
        return -L_EBADF;
    if (!fd_is_valid(t, (int)arg))
        return -L_EBADF;
    return (int)arg;
}

static int linux_copy_path(char *dst, uint64_t user_path)
{
    for (int i = 0; i < 128; i++) {
        char c;
        if (copy_from_user(&c, user_path + (uint64_t)i, 1) != 0)
            return -L_EFAULT;
        dst[i] = c;
        if (c == '\0')
            return i == 0 ? -2 /* empty */ : 0;
    }
    return -L_ENAMETOOLONG;
}

/* Resolve a user path against dirfd (AT_FDCWD = cwd, a real
 * directory fd, or ignored for absolute paths) into an absolute
 * normalized kernel path (M12). Empty path: -2 sentinel so
 * AT_EMPTY_PATH callers can special-case it; others map to
 * ENOENT like Linux. */
static int linux_resolve(task_t *t, int64_t dirfd, uint64_t user_path,
                         char *out)
{
    char raw[128];
    int rc = linux_copy_path(raw, user_path);
    if (rc != 0)
        return rc;
    char cwdbase[128];
    const char *base = "/";
    char dirbase[128];
    if (raw[0] != '/' && dirfd == -100) {
        /* Relative to cwd: validate cwd identity (inode +
         * generation) so a replaced/removed cwd is ENOENT,
         * never a silent redirect (review M2). */
        int crc = vfs_cwd_base(t, cwdbase, sizeof(cwdbase));
        if (crc != 0)
            return (int)linux_err(crc);
        base = cwdbase;
    }
    if (raw[0] != '/' && dirfd != -100) {
        int dfd = linux_fd_arg(t, (uint64_t)dirfd);
        if (dfd < 0)
            return dfd;
        int v = fd_pin(t, dfd, NULL);
        if (v == FD_CLOSED)
            return -L_EBADF;
        if (v < 0) { /* console/pipe */
            fd_unpin(v);
            return -L_ENOTDIR;
        }
        rc = vfs_fd_path_idx(v, dirbase, sizeof(dirbase));
        fd_unpin(v);
        if (rc != 0)
            return (int)linux_err(rc);
        base = dirbase;
    }
    if (tushi_path_resolve(base, raw, out, 128) != 0)
        return -L_ENAMETOOLONG;
    return 0;
}

/* POSIX shm (M16): musl shm_open opens /dev/shm/<name> and
 * shm_unlink unlinks it. /dev is a read-only virtual namespace,
 * so a valid shm name redirects to a real TushiFS file
 * /tmp/.shm-<name>: ftruncate/mmap MAP_SHARED/msync then run
 * on the true file-backed shared mapping, with file mode and
 * O_CREAT/O_EXCL semantics from the normal open path. Declared
 * limits: the object persists in /tmp across reboots (no
 * tmpfs), /dev/shm itself is not listable/stat-able, name max
 * 64 chars without '/'. Returns 1 when redirected, 0 when the
 * path is not a shm path, negative errno for a bad shm name. */
static int linux_shm_redirect(char *path)
{
    static const char prefix[] = "/dev/shm/";
    for (int i = 0; prefix[i]; i++)
        if (path[i] != prefix[i])
            return 0;
    const char *name = path + sizeof(prefix) - 1;
    int n = 0;
    while (name[n]) {
        if (name[n] == '/')
            return -L_EINVAL;
        n++;
    }
    if (n == 0 || n > 64 ||
        (n == 1 && name[0] == '.') ||
        (n == 2 && name[0] == '.' && name[1] == '.'))
        return -L_EINVAL;
    char out[128];
    const char *pre = "/tmp/.shm-";
    int i = 0;
    while (pre[i]) {
        out[i] = pre[i];
        i++;
    }
    for (int j = 0; j < n; j++)
        out[i++] = name[j];
    out[i] = '\0';
    for (int j = 0; j <= i; j++)
        path[j] = out[j];
    return 1;
}

/* Linux open flags -> native. access mode in low 2 bits.
 * dirfd is AT_FDCWD or a real directory fd (M12); mode is the
 * creation mode (masked by umask in the VFS). */
static int64_t linux_open_at(task_t *t, int64_t dirfd,
                             uint64_t user_path, uint64_t lflags,
                             uint64_t mode)
{
    /* O_PATH/O_SEARCH (010000000): implemented SWARM2 track D
     * (GNU tar -C opens the target dir O_SEARCH + fchdir).
     * The fd only names the object: access mode, O_CREAT,
     * O_TRUNC and O_APPEND are ignored like Linux, I/O on it
     * is EBADF (FD_FLAG_PATH in compat.c). Declared
     * simplification: the underlying read-only open still
     * applies read-permission checks, where Linux O_PATH
     * needs only search permission on the path. */
    int is_path = (lflags & 010000000ULL) != 0;
    if (lflags & 020000000ULL) /* O_TMPFILE */
        return -L_ENOSYS;
    /* O_NOFOLLOW (0400000): final symlink is ELOOP (M14). */
    /* Known-flag validation (M13): O_LARGEFILE (musl adds it),
     * O_NOATIME (no atime stored: exact), O_SYNC/O_DSYNC/
     * O_RSYNC (writes are write-through to the block device:
     * declared) and O_NOCTTY (0400: no controlling terminal
     * exists to acquire, so accepting is exact, declared) are
     * accepted; O_DIRECT/O_ASYNC and unknown bits are EINVAL,
     * never silently ignored. */
    if (lflags & (040000ULL | 020000ULL)) /* DIRECT|ASYNC */
        return -L_EINVAL;
    if (lflags & ~(uint64_t)(03 | 0100 | 0200 | 0400 | 01000 | 02000 |
                             04000 | 010000 | 0400000 | 0200000 |
                             02000000 | 0100000 | 04010000 |
                             01000000 | 020000000 | 010000000))
        return -L_EINVAL;
    uint64_t flags = 0;
    if (is_path)
        flags |= TUSHI_OPEN_READ_ONLY;
    else switch (lflags & 3) {
    case 0: flags |= TUSHI_OPEN_READ_ONLY; break;
    case 1: flags |= TUSHI_OPEN_WRITE_ONLY; break;
    case 2: break; /* RDWR */
    default: return -L_EINVAL;
    }
    if (!is_path && (lflags & 0100)) /* O_CREAT */
        flags |= TUSHI_OPEN_CREATE;
    if (!is_path && (lflags & 01000)) /* O_TRUNC */
        flags |= TUSHI_OPEN_TRUNC;
    if (!is_path && (lflags & 02000)) /* O_APPEND */
        flags |= TUSHI_OPEN_APPEND;
    if (lflags & 0400000) /* O_NOFOLLOW */
        flags |= TUSHI_OPEN_NOFOLLOW;
    char path[128];
    int rc = linux_resolve(t, dirfd, user_path, path);
    if (rc == -2)
        return -L_ENOENT;
    if (rc != 0)
        return rc;
    rc = linux_shm_redirect(path); /* shm_open (M16) */
    if (rc < 0)
        return rc;
    if (!is_path && (lflags & 0200) && (lflags & 0100)) {
        /* O_EXCL|O_CREAT: lstat, so even a dangling symlink
         * counts as existing */
        tushi_stat_t st;
        if (vfs_lstat_path(t, path, &st) == 0)
            return -L_EEXIST;
    }
    if (lflags & 0200000) { /* O_DIRECTORY */
        tushi_stat_t st;
        rc = vfs_stat_path(t, path, &st);
        if (rc != 0)
            return linux_err(rc);
        if (!st.is_dir)
            return -L_ENOTDIR;
    }
    /* CLOEXEC/NONBLOCK installed atomically with the slot
     * under fd_mutex (review M13 H1), never written after. */
    int fd_flags = 0;
    if (lflags & 04000) /* O_NONBLOCK */
        fd_flags |= FD_FLAG_NONBLOCK;
    if (lflags & 02000000) /* O_CLOEXEC */
        fd_flags |= FD_FLAG_CLOEXEC;
    if (is_path)
        fd_flags |= FD_FLAG_PATH;
    int64_t fd = vfs_open_path(t, path, flags,
                               (!is_path && (lflags & 0100))
                                   ? (int)(mode & 0777) : -1,
                               fd_flags);
    return linux_err(fd);
}

static void linux_realtime_ts(uint64_t ts[2]); /* below */

/* Console/pipe/socket fstat: no stored times, report now. */
static void linux_stat_times_now(tushi_stat_t *st)
{
    uint64_t ts[2];
    linux_realtime_ts(ts);
    st->atime_sec = st->mtime_sec = st->ctime_sec =
        (int64_t)ts[0];
    st->atime_nsec = st->mtime_nsec = st->ctime_nsec =
        (uint32_t)ts[1];
}

/* struct stat (x86-64 Linux, 144 bytes) filled from tushi_stat. */
static int64_t linux_stat_fill(const tushi_stat_t *st, uint64_t mode,
                               uint64_t user_buf)
{
    uint8_t buf[144];
    memset(buf, 0, sizeof(buf));
    uint64_t nlink = 1;
    uint64_t blksize = 4096;
    uint64_t blocks = (st->size + 511) / 512;
    uint32_t uid = st->owner_uid, gid = st->owner_gid;
    memcpy(buf + 0, &(uint64_t){1}, 8);        /* st_dev */
    memcpy(buf + 8, &st->inode, 8);            /* st_ino */
    memcpy(buf + 16, &nlink, 8);               /* st_nlink */
    memcpy(buf + 24, &mode, 4);                /* st_mode (u32) */
    memcpy(buf + 28, &uid, 4);
    memcpy(buf + 32, &gid, 4);
    memcpy(buf + 40, &(uint64_t){st->rdev}, 8); /* st_rdev (M14) */
    memcpy(buf + 48, &st->size, 8);            /* st_size */
    memcpy(buf + 56, &blksize, 8);             /* st_blksize */
    memcpy(buf + 64, &blocks, 8);              /* st_blocks */
    memcpy(buf + 72, &st->atime_sec, 8);       /* st_atime */
    memcpy(buf + 80, &(uint64_t){st->atime_nsec}, 8);
    memcpy(buf + 88, &st->mtime_sec, 8);       /* st_mtime */
    memcpy(buf + 96, &(uint64_t){st->mtime_nsec}, 8);
    memcpy(buf + 104, &st->ctime_sec, 8);      /* st_ctime */
    memcpy(buf + 112, &(uint64_t){st->ctime_nsec}, 8);
    if (copy_to_user(user_buf, buf, sizeof(buf)) != 0)
        return -L_EFAULT;
    return 0;
}

static uint64_t linux_mode_of(const tushi_stat_t *st)
{
    uint64_t type = st->type == TUSHI_TYPE_DIR ? 0040000u
                    : st->type == TUSHI_TYPE_LINK ? 0120000u
                    : st->type == TUSHI_TYPE_CHAR ? 0020000u
                                                  : 0100000u;
    return type | (st->perms & 07777u); /* incl. sticky (M14) */
}

static int64_t linux_stat_common(uint64_t user_path, uint64_t user_buf,
                                 int by_fd, uint64_t fd, int follow)
{
    task_t *t = task_current();
    tushi_stat_t st;
    memset(&st, 0, sizeof(st));
    if (by_fd) {
        int fdi = linux_fd_arg(t, fd);
        if (fdi < 0)
            return fdi;
        fd = (uint64_t)fdi;
        int v = fd_pin(t, fdi, NULL);
        if (v == FD_CLOSED)
            return -L_EBADF;
        if (FD_IS_CONSOLE(v)) {
            fd_unpin(v);
            st.perms = 0620;
            st.type = TUSHI_TYPE_CHAR;
            st.rdev = (5u << 8) | 0u; /* /dev/tty */
            st.inode = fd + 1;
            st.owner_uid = (uint32_t)t->uid;
            st.owner_gid = (uint32_t)t->gid;
            linux_stat_times_now(&st);
            return linux_stat_fill(&st, 0020000u | 0620, user_buf);
        }
        if (FD_IS_PIPE(v)) {
            fd_unpin(v);
            st.perms = 0600;
            st.type = TUSHI_TYPE_REG; /* mode forced FIFO below */
            st.inode = 1000 + (uint64_t)FD_PIPE_IDX(v);
            st.owner_uid = (uint32_t)t->uid;
            st.owner_gid = (uint32_t)t->gid;
            linux_stat_times_now(&st);
            return linux_stat_fill(&st, 0010000u | 0600, user_buf);
        }
        if (FD_IS_IPC(v)) {
            int is_sock = ipc_is_socket(v);
            fd_unpin(v);
            st.perms = 0600;
            st.inode = 2000 + (uint64_t)FD_IPC_IDX(v);
            st.owner_uid = (uint32_t)t->uid;
            st.owner_gid = (uint32_t)t->gid;
            linux_stat_times_now(&st);
            return linux_stat_fill(
                &st, (is_sock ? 0140000u : 0010000u) | 0600,
                user_buf);
        }
        int rc = vfs_fstat_idx(v, &st);
        fd_unpin(v);
        if (rc != 0)
            return linux_err(rc);
    } else {
        char path[128];
        int rc = linux_resolve(t, -100, user_path, path);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        rc = follow ? vfs_stat_path(t, path, &st)
                    : vfs_lstat_path(t, path, &st);
        if (rc != 0)
            return linux_err(rc);
    }
    return linux_stat_fill(&st, linux_mode_of(&st), user_buf);
}

static uint64_t g_random_state;
static int64_t linux_getrandom(uint64_t user_buf, uint64_t len)
{
    if (len > 4096)
        return -L_EINVAL;
    if (!user_range_writable(user_buf, len))
        return -L_EFAULT;
    if (!g_random_state) {
        uint32_t lo, hi;
        __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
        g_random_state = ((uint64_t)hi << 32 | lo) ^
                         pit_ticks() * 0x9e3779b97f4a7c15ULL;
        if (!g_random_state)
            g_random_state = 0x123456789abcdefULL;
    }
    g_random_state ^= (uint64_t)task_current()->id *
                      0x2545f4914f6cdd1dULL;
    uint8_t buf[256];
    uint64_t done = 0;
    while (done < len) {
        uint64_t chunk = len - done;
        if (chunk > sizeof(buf))
            chunk = sizeof(buf);
        /* Generate under cli: the shared state must not be
         * interleaved by a preempted second caller. */
        uint64_t fl = hal_read_rflags();
        hal_cli();
        for (uint64_t i = 0; i < chunk; i++) {
            g_random_state ^= g_random_state << 13;
            g_random_state ^= g_random_state >> 7;
            g_random_state ^= g_random_state << 17;
            buf[i] = (uint8_t)(g_random_state >> 32);
        }
        if (fl & (1ULL << 9))
            hal_sti();
        if (copy_to_user(user_buf + done, buf, chunk) != 0)
            return -L_EFAULT;
        done += chunk;
    }
    return (int64_t)len;
}

static int64_t linux_write_all(uint64_t fd, uint64_t buf, uint64_t len)
{
    uint64_t done = 0;
    while (done < len) {
        uint64_t chunk = len - done;
        if (chunk > TUSHI_SYSCALL_MAX_TRANSFER)
            chunk = TUSHI_SYSCALL_MAX_TRANSFER;
        int64_t r = sys_write(fd, buf + done, chunk);
        if (r < 0)
            return done ? (int64_t)done : linux_err(r);
        if (r == 0)
            break;
        done += (uint64_t)r;
    }
    return (int64_t)done;
}

static int64_t linux_wait4(task_t *t, int64_t pid, uint64_t user_status,
                           uint64_t options, uint64_t user_rusage)
{
    /* WNOHANG|WUNTRACED|WCONTINUED (M16 job control). */
    if (options & ~(uint64_t)(1 | 2 | 8))
        return -L_EINVAL;
    int sel_kind, sel_id;
    if (pid > 0) {
        if (pid > 0x7fffffffLL)
            return -L_ECHILD; /* never truncate a hostile pid */
        sel_kind = WAIT_SEL_PID;
        sel_id = (int)pid;
    } else if (pid == 0) {
        sel_kind = WAIT_SEL_PGID; /* caller's process group */
        sel_id = t->pgid;
    } else if (pid == -1) {
        sel_kind = WAIT_SEL_ANY;
        sel_id = 0;
    } else {
        if (pid < -0x7fffffffLL)
            return -L_ECHILD;
        sel_kind = WAIT_SEL_PGID;
        sel_id = (int)-pid;
    }
    if (user_status && !user_range_writable(user_status, 4))
        return -L_EFAULT;
    if (user_rusage && !user_range_writable(user_rusage, 144))
        return -L_EFAULT;
    int want = WAIT_WANT_EXIT |
               ((options & 2) ? WAIT_WANT_STOP : 0) |
               ((options & 8) ? WAIT_WANT_CONT : 0);
    for (;;) {
        wait_event_t ev;
        int rc = task_wait_child_peek(t->tgid, sel_kind, sel_id,
                                      want, &ev);
        if (rc < 0)
            return -L_ECHILD;
        if (rc == 1) {
            int32_t status = ev.kind == WAIT_EV_STOP
                                 ? ((ev.signal << 8) | 0x7f)
                             : ev.kind == WAIT_EV_CONT
                                 ? 0xffff
                             : ev.signal ? ev.signal
                                         : ((ev.code & 0xff) << 8);
            if (user_status &&
                copy_to_user(user_status, &status, 4) != 0) {
                task_wait_child_abort(&ev);
                return -L_EFAULT; /* status not lost */
            }
            if (user_rusage) {
                uint8_t zero[144];
                memset(zero, 0, sizeof(zero));
                if (copy_to_user(user_rusage, zero,
                                 sizeof(zero)) != 0) {
                    task_wait_child_abort(&ev);
                    return -L_EFAULT;
                }
            }
            if (task_wait_child_commit(&ev) != 0)
                continue; /* raced a transition: re-peek */
            return ev.child_pid;
        }
        if (options & 1) /* WNOHANG */
            return 0;
        if (signal_deliverable(t))
            return -L_EINTR;
        task_sleep(1);
    }
}

/* ---- Wayland subset: memfd + display bridge over IPC sockets ---- */
#define L_ENOTSOCK 88
#define L_EADDRINUSE 98
#define L_EOPNOTSUPP 95
#define L_EAFNOSUPPORT 97
#define L_EPROTONOSUPPORT 93
#define L_EISCONN 106
#define L_ENOTCONN 107
#define L_ECONNREFUSED 111

static int wl_owner_alive(int tgid)
{
    task_t *o = task_by_pid(tgid);
    return o && o->is_user && o->state != TASK_ZOMBIE &&
           o->state != TASK_REAPING;
}
/* Encoded fd value for slot fd, or FD_CLOSED. Caller does not hold
 * fd_mutex. */
static int wl_fd_encoded(task_t *t, int fd)
{
    if (fd < 0 || fd >= TASK_FD_MAX)
        return FD_CLOSED;
    fd_lock(t);
    int v = t->fds[fd];
    fd_unlock(t);
    return v;
}
static wl_memfd_t *wl_memfd_of(task_t *t, int fd)
{
    int i = wl_memfd_index(wl_fd_encoded(t, fd));
    if (i < 0)
        return NULL;
    wl_memfd_t *m = &g_wl_memfds[i];
    if (!m->used || m->owner_tgid != t->tgid ||
        m->owner_proc != t->proc)
        return NULL;
    return m;
}
static int wl_fd_is_wl(task_t *t, int fd)
{
    return wl_memfd_index(wl_fd_encoded(t, fd)) >= 0;
}
static int wl_task_has_wl_fd(task_t *t)
{
    fd_lock(t);
    int found = 0;
    for (int i = 0; i < TASK_FD_MAX; i++)
        if (wl_memfd_index(t->fds[i]) >= 0)
            found = 1;
    fd_unlock(t);
    return found;
}
/* Allocate an fd slot holding `encoded`. Returns fd or -errno. */
static int wl_fd_install(task_t *t, int encoded, int flags)
{
    fd_lock(t);
    int limit = process_fd_limit(t);
    int slot = -1;
    for (int i = 0; i < limit; i++)
        if (t->fds[i] == FD_CLOSED) {
            slot = i;
            break;
        }
    if (slot >= 0) {
        t->fds[slot] = encoded;
        t->fd_flags[slot] = flags;
    }
    fd_unlock(t);
    return slot >= 0 ? slot : -L_EMFILE;
}

static wl_bridge_t *wl_bridge_of_client(int client_encoded)
{
    int peer = ipc_peer_encoded(client_encoded);
    if (!peer)
        return NULL;
    for (int i = 0; i < WL_BRIDGE_MAX; i++)
        if (g_wl_bridge[i].used &&
            g_wl_bridge[i].server_encoded == peer)
            return &g_wl_bridge[i];
    return NULL;
}

/* Push one fragment into the desktop mailbox, nonblocking.
 * sender_pid is the client pid the desktop keys its wl_server_t
 * on. 0 ok, -L_EAGAIN mailbox full, -L_EPIPE desktop gone. */
static int wl_send_frag(int sender_pid, int desktop_pid,
                        const wl_frag_t *frag)
{
    task_t *dst = task_by_pid(desktop_pid);
    if (!dst || !dst->is_user || dst->state == TASK_ZOMBIE ||
        dst->state == TASK_REAPING)
        return -L_EPIPE;
    tushi_ipc_msg_t msg;
    memset(&msg, 0, sizeof(msg));
    msg.sender = sender_pid;
    msg.len = sizeof(*frag);
    memcpy(msg.data, frag, sizeof(*frag));
    uint64_t flags = hal_read_rflags();
    hal_cli();
    int ok = dst->id == desktop_pid &&
             ipc_ring_push(&dst->mailbox, &msg) == 0;
    if (ok)
        task_wake_one(&dst->ipc_recv_waiters);
    if (flags & (1ULL << 9))
        hal_sti();
    return ok ? 0 : -L_EAGAIN;
}

static void wl_bridge_release_anc(int encoded, int kind)
{
    if (kind == WL_FD_KIND_PIPE) {
        fd_unpin(encoded); /* drop the sendmsg pin reference */
    } else {
        int mi = wl_memfd_index(encoded);
        if (mi >= 0 && g_wl_memfds[mi].used &&
            g_wl_memfds[mi].granted) {
            sys_shm_unref(g_wl_memfds[mi].shm_id);
            g_wl_memfds[mi].used = 0;
        }
    }
}
static void wl_bridge_drop(wl_bridge_t *b, int notify_desktop)
{
    for (int i = 0; i < b->fd_count; i++) {
        int idx = (b->fd_head + i) & 3;
        if (b->fd_q[idx].kind == WL_FD_KIND_PIPE)
            fd_unpin(b->fd_q[idx].id);
    }
    for (int i = 0; i < b->anc_count; i++) {
        int idx = (b->anc_head + i) & 3;
        wl_bridge_release_anc(b->anc_q[idx].encoded,
                              b->anc_q[idx].kind);
    }
    if (notify_desktop && !b->close_sent) {
        wl_frag_t frag;
        memset(&frag, 0, sizeof(frag));
        frag.magic = WL_FRAG_MAGIC;
        frag.flags = WL_FRAG_FLAG_CLOSE;
        frag.shm_id = -1;
        /* Best effort: if the mailbox is full the desktop also
         * reaps dead clients by pid. */
        wl_send_frag(b->client_tgid, b->desktop_pid, &frag);
    }
    ipc_kernel_close(b->server_encoded);
    memset(b, 0, sizeof(*b));
}

/* Drain every bridge connection: socket stream -> desktop
 * mailbox fragments. Caller holds g_wl_mutex. Data that does not
 * fit the mailbox stays in the socket ring (one stashed fragment
 * at most), so client send backpressure is the real socket
 * backpressure. EOF/reset from the client becomes the CLOSE
 * fragment and frees the connection. */
static void wl_bridge_pump_locked(void)
{
    for (int i = 0; i < WL_BRIDGE_MAX; i++) {
        wl_bridge_t *b = &g_wl_bridge[i];
        if (!b->used)
            continue;
        if (!wl_owner_alive(b->desktop_pid)) {
            wl_bridge_drop(b, 0);
            continue;
        }
        for (;;) {
            if (b->stash_valid) {
                int rc = wl_send_frag(b->client_tgid,
                                      b->desktop_pid, &b->stash);
                if (rc == -L_EAGAIN)
                    break;
                b->stash_valid = 0;
                if (rc != 0) {
                    wl_bridge_drop(b, 0);
                    break;
                }
                continue;
            }
            wl_frag_t frag;
            memset(&frag, 0, sizeof(frag));
            frag.magic = WL_FRAG_MAGIC;
            frag.shm_id = -1;
            int64_t n = ipc_kernel_recv(b->server_encoded,
                                        frag.data,
                                        sizeof(frag.data));
            if (n == -L_EAGAIN)
                break;
            if (n <= 0) { /* EOF or reset: client gone */
                wl_bridge_drop(b, 1);
                break;
            }
            frag.len = (uint32_t)n;
            if (b->fd_count > 0) {
                frag.shm_id = b->fd_q[b->fd_head].id;
                frag.flags |= b->fd_q[b->fd_head].kind ==
                                      WL_FD_KIND_PIPE
                                  ? WL_FRAG_FLAG_FD_PIPE
                                  : WL_FRAG_FLAG_FD_SHM;
                b->fd_head = (b->fd_head + 1) & 3;
                b->fd_count--;
            }
            int rc = wl_send_frag(b->client_tgid, b->desktop_pid,
                                  &frag);
            if (rc == -L_EAGAIN) {
                b->stash = frag;
                b->stash_valid = 1;
                break;
            }
            if (rc != 0) {
                wl_bridge_drop(b, 0);
                break;
            }
        }
    }
}
static void wl_bridge_pump(void)
{
    if (!g_wl_listener)
        return;
    mutex_lock(&g_wl_mutex);
    wl_bridge_pump_locked();
    mutex_unlock(&g_wl_mutex);
}

/* Desktop -> client: see declaration near sys_ipc_send. Only the
 * framebuffer owner may inject fragments, only into a bridged
 * Wayland connection of the destination process. Bytes land in
 * the real socket ring via the kernel endpoint. */
static int wl_ipc_intercept(task_t *dst, const uint8_t *data,
                            uint64_t len, int64_t *rc_out)
{
    if (len != sizeof(wl_frag_t))
        return 0;
    wl_frag_t frag;
    memcpy(&frag, data, sizeof(frag));
    if (frag.magic != WL_FRAG_MAGIC)
        return 0;
    task_t *t = task_current();
    if (sys_fb_owner() != t->id)
        return 0; /* not the display server: ordinary mailbox msg */
    if (frag.len > sizeof(frag.data)) {
        *rc_out = -TUSHI_EINVAL;
        return 1;
    }
    mutex_lock(&g_wl_mutex);
    wl_bridge_t *b = NULL;
    for (int i = 0; i < WL_BRIDGE_MAX; i++)
        if (g_wl_bridge[i].used &&
            g_wl_bridge[i].client_tgid == dst->tgid &&
            g_wl_bridge[i].client_proc == dst->proc)
            b = &g_wl_bridge[i];
    if (!b) {
        mutex_unlock(&g_wl_mutex);
        *rc_out = -TUSHI_ESRCH;
        return 1;
    }
    /* WAYLAND2 fd delivery (keymap shm, clipboard pipe): queue
     * the ancillary fd BEFORE the bytes enter the socket ring,
     * so the client's recvmsg that returns these bytes (or an
     * earlier chunk) already carries the fd in libwayland's fd
     * queue ahead of the message that references it. */
    int anc_encoded = 0, anc_kind = 0;
    if ((frag.flags & (WL_FRAG_FLAG_FD_SHM | WL_FRAG_FLAG_FD_PIPE)) ==
        (WL_FRAG_FLAG_FD_SHM | WL_FRAG_FLAG_FD_PIPE)) {
        mutex_unlock(&g_wl_mutex);
        *rc_out = -TUSHI_EINVAL;
        return 1;
    }
    if (frag.flags & WL_FRAG_FLAG_FD_PIPE) {
        if (!FD_IS_PIPE(frag.shm_id)) {
            mutex_unlock(&g_wl_mutex);
            *rc_out = -TUSHI_EINVAL;
            return 1;
        }
        if (frag.flags & WL_FRAG_FLAG_CLOSE) {
            /* Undeliverable clipboard fd (owner gone): release
             * the reference the client's sendmsg pinned. */
            fd_unpin(frag.shm_id);
            mutex_unlock(&g_wl_mutex);
            *rc_out = 0;
            return 1;
        }
        anc_encoded = frag.shm_id;
        anc_kind = WL_FD_KIND_PIPE;
    } else if (frag.flags & WL_FRAG_FLAG_FD_SHM) {
        uint64_t shm_size = 0;
        if (frag.shm_id <= 0 ||
            sys_shm_ref(frag.shm_id, &shm_size) != 0) {
            mutex_unlock(&g_wl_mutex);
            *rc_out = -TUSHI_EINVAL;
            return 1;
        }
        int slot = -1;
        for (int i = 0; i < WL_MEMFD_MAX; i++)
            if (!g_wl_memfds[i].used ||
                !wl_owner_alive(g_wl_memfds[i].owner_tgid)) {
                slot = i;
                break;
            }
        if (slot < 0) {
            sys_shm_unref(frag.shm_id);
            mutex_unlock(&g_wl_mutex);
            *rc_out = -TUSHI_ENOMEM;
            return 1;
        }
        wl_memfd_t *m = &g_wl_memfds[slot];
        memset(m, 0, sizeof(*m));
        m->used = 1;
        m->refs = 1;
        m->granted = 1;
        m->owner_tgid = b->client_tgid;
        m->owner_proc = b->client_proc;
        m->shm_id = frag.shm_id;
        m->size = shm_size;
        anc_encoded = WL_MEMFD_ENCODE(slot);
        anc_kind = WL_FD_KIND_SHM;
    }
    if (anc_kind) {
        if (b->anc_count >= 4) {
            wl_bridge_release_anc(anc_encoded, anc_kind);
            mutex_unlock(&g_wl_mutex);
            *rc_out = -TUSHI_EAGAIN; /* client must recv first */
            return 1;
        }
        int idx = (b->anc_head + b->anc_count) & 3;
        b->anc_q[idx].encoded = anc_encoded;
        b->anc_q[idx].kind = anc_kind;
        b->anc_count++;
    }
    int64_t n = frag.len
                    ? ipc_kernel_send(b->server_encoded, frag.data,
                                      frag.len)
                    : 0;
    if (n < 0 || (uint64_t)n < frag.len) {
        if (anc_kind) { /* roll back: desktop retry re-queues */
            b->anc_count--;
            wl_bridge_release_anc(anc_encoded, anc_kind);
        }
        mutex_unlock(&g_wl_mutex);
        *rc_out = -TUSHI_EAGAIN; /* desktop retries, bounded */
        return 1;
    }
    if (frag.flags & WL_FRAG_FLAG_CLOSE)
        wl_bridge_drop(b, 0); /* EOF for the client recv */
    mutex_unlock(&g_wl_mutex);
    *rc_out = 0;
    return 1;
}

/* Ensure the kernel listener on WL_DISPLAY_PATH exists for the
 * current display server, creating /run/user/1000 and the socket
 * file as the desktop task. Called before a client connect() to
 * that path, so bind/listen/accept are the generic IPC ones.
 * Returns 0 when a listener is ready, negative Linux errno
 * (ECONNREFUSED when no desktop owns the framebuffer). */
static int wl_bridge_ensure_listener(void)
{
    int64_t owner = sys_fb_owner();
    if (owner <= 0 || !wl_owner_alive((int)owner))
        return -L_ECONNREFUSED;
    mutex_lock(&g_wl_mutex);
    if (g_wl_listener && g_wl_listener_desktop == (int)owner) {
        mutex_unlock(&g_wl_mutex);
        return 0;
    }
    if (g_wl_listener) {
        /* Desktop restarted: drop the stale listener + its
         * connections, unlink the stale socket file, rebind. */
        for (int i = 0; i < WL_BRIDGE_MAX; i++)
            if (g_wl_bridge[i].used)
                wl_bridge_drop(&g_wl_bridge[i], 0);
        ipc_kernel_close(g_wl_listener);
        g_wl_listener = 0;
        task_t *desk = task_by_pid((int)owner);
        if (desk)
            vfs_unlink_path(desk, WL_DISPLAY_PATH, 0);
    }
    task_t *desk = task_by_pid((int)owner);
    if (!desk) {
        mutex_unlock(&g_wl_mutex);
        return -L_ECONNREFUSED;
    }
    /* Runtime dirs are kernel-created (logind analogue): the
     * desktop is uid 1000 and cannot mkdir in the root-owned /. */
    vfs_mkdir_kernel("/run", 0755, 0, 0);
    vfs_mkdir_kernel("/run/user", 0755, 0, 0);
    vfs_mkdir_kernel("/run/user/1000", 0700, desk->uid,
                     desk->gid);
    /* Encoded endpoints are <= FD_IPC_BASE; errors are small
     * negative errno values above it. */
    int64_t enc = ipc_kernel_unix_listen(desk, WL_DISPLAY_PATH,
                                         WL_BRIDGE_MAX);
    if (enc == -L_EADDRINUSE) {
        /* Stale socket file with no listener (previous desktop
         * died before any connect recreated it): unlink+retry. */
        vfs_unlink_path(desk, WL_DISPLAY_PATH, 0);
        enc = ipc_kernel_unix_listen(desk, WL_DISPLAY_PATH,
                                     WL_BRIDGE_MAX);
    }
    if (enc > FD_IPC_BASE) {
        klog(LOG_WARN, "wayland",
             "display listener bind failed rc=%d",
             (uint64_t)(int64_t)enc);
        mutex_unlock(&g_wl_mutex);
        return (int)enc;
    }
    g_wl_listener = (int)enc;
    g_wl_listener_desktop = (int)owner;
    mutex_unlock(&g_wl_mutex);
    return 0;
}

/* After a successful client connect() to WL_DISPLAY_PATH: accept
 * the queued connection kernel-side and register the bridge.
 * Returns 0, or negative errno (caller then fails the connect by
 * shutting the client socket down: no half-open display conn). */
static int wl_bridge_accept(task_t *client)
{
    mutex_lock(&g_wl_mutex);
    int64_t server = g_wl_listener
                         ? ipc_kernel_accept(g_wl_listener)
                         : -L_ECONNREFUSED;
    if (server > FD_IPC_BASE) { /* errno, not an encoded endpoint */
        mutex_unlock(&g_wl_mutex);
        return (int)server;
    }
    wl_bridge_t *b = NULL;
    for (int i = 0; i < WL_BRIDGE_MAX; i++)
        if (!g_wl_bridge[i].used)
            b = &g_wl_bridge[i];
    if (!b) {
        ipc_kernel_close((int)server);
        mutex_unlock(&g_wl_mutex);
        return -L_ENOMEM;
    }
    memset(b, 0, sizeof(*b));
    b->used = 1;
    b->server_encoded = (int)server;
    b->client_tgid = client->tgid;
    b->client_proc = client->proc;
    b->desktop_pid = g_wl_listener_desktop;
    mutex_unlock(&g_wl_mutex);
    return 0;
}

/* Queue an SCM_RIGHTS fd (shm id or encoded pipe) for the next
 * fragment pumped on this connection. 0 ok, -L_EINVAL when the
 * socket is not a bridged Wayland connection or the queue is
 * full (desktop fd_queue depth). */
static int wl_bridge_queue_fd(int client_encoded, int32_t id,
                              int kind)
{
    mutex_lock(&g_wl_mutex);
    wl_bridge_t *b = wl_bridge_of_client(client_encoded);
    int rc = 0;
    if (!b || b->fd_count >= 4)
        rc = -L_EINVAL;
    else {
        int idx = (b->fd_head + b->fd_count) & 3;
        b->fd_q[idx].id = id;
        b->fd_q[idx].kind = kind;
        b->fd_count++;
    }
    mutex_unlock(&g_wl_mutex);
    return rc;
}
static void wl_bridge_unqueue_fd(int client_encoded, int32_t id,
                                 int kind)
{
    mutex_lock(&g_wl_mutex);
    wl_bridge_t *b = wl_bridge_of_client(client_encoded);
    if (b) {
        for (int i = b->fd_count - 1; i >= 0; i--) {
            int idx = (b->fd_head + i) & 3;
            if (b->fd_q[idx].id == id &&
                b->fd_q[idx].kind == kind) {
                for (int j = i; j + 1 < b->fd_count; j++)
                    b->fd_q[(b->fd_head + j) & 3] =
                        b->fd_q[(b->fd_head + j + 1) & 3];
                b->fd_count--;
                break;
            }
        }
    }
    mutex_unlock(&g_wl_mutex);
    if (kind == WL_FD_KIND_PIPE)
        fd_unpin(id); /* send failed: drop the pin reference */
}
/* Install up to max pending ancillary fds into task t's fd
 * table for a recvmsg on a bridged Wayland socket. Returns the
 * number installed (fds written to out[]), 0 when none pending
 * or the socket is not bridged. Installed slots own the queued
 * reference; close releases it (pipe unref / memfd hook). */
static int wl_bridge_take_anc(task_t *t, int client_encoded,
                              int max, int cloexec, int *out)
{
    mutex_lock(&g_wl_mutex);
    wl_bridge_t *b = wl_bridge_of_client(client_encoded);
    int n = 0;
    while (b && b->anc_count > 0 && n < max) {
        int encoded = b->anc_q[b->anc_head].encoded;
        int fd = wl_fd_install(t, encoded,
                               cloexec ? FD_FLAG_CLOEXEC : 0);
        if (fd < 0)
            break; /* EMFILE: keep queued for a later recvmsg */
        out[n++] = fd;
        b->anc_head = (b->anc_head + 1) & 3;
        b->anc_count--;
    }
    mutex_unlock(&g_wl_mutex);
    return n;
}
static int wl_is_bridge_client(int client_encoded)
{
    mutex_lock(&g_wl_mutex);
    int yes = wl_bridge_of_client(client_encoded) != NULL;
    mutex_unlock(&g_wl_mutex);
    return yes;
}

/* memfd_create(319): name ignored (anonymous), flags MFD_CLOEXEC
 * and MFD_ALLOW_SEALING accepted; sealing itself is ENOSYS via
 * fcntl default, declared. */
static int64_t wl_memfd_create(task_t *t, uint64_t name_ptr,
                               uint64_t flags)
{
    if (flags & ~(uint64_t)(1 | 2))
        return -L_EINVAL;
    /* Name is not stored, but the pointer must be a valid
     * NUL-terminated user string (Linux EFAULT/EINVAL). */
    for (int i = 0; i < 256; i++) {
        char c;
        if (copy_from_user(&c, name_ptr + (uint64_t)i, 1) != 0)
            return -L_EFAULT;
        if (!c)
            goto name_ok;
    }
    return -L_EINVAL; /* name too long */
name_ok:;
    int slot = -1;
    for (int i = 0; i < WL_MEMFD_MAX; i++) {
        if (!g_wl_memfds[i].used ||
            !wl_owner_alive(g_wl_memfds[i].owner_tgid)) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return -L_ENOMEM;
    wl_memfd_t *m = &g_wl_memfds[slot];
    memset(m, 0, sizeof(*m));
    m->used = 1;
    m->refs = 1;
    m->owner_tgid = t->tgid;
    m->owner_proc = t->proc;
    int fd = wl_fd_install(t, WL_MEMFD_ENCODE(slot),
                           (flags & 1) ? FD_FLAG_CLOEXEC : 0);
    if (fd < 0) {
        m->used = 0;
        return fd;
    }
    return fd;
}
/* Scratch user page for sys_shm_create/map_for info output. */
static int64_t wl_shm_info_scratch(uint64_t *scratch_out)
{
    int64_t addr = process_mmap(4096, TUSHI_PROT_READ |
                                          TUSHI_PROT_WRITE);
    if (addr < 0)
        return addr;
    *scratch_out = (uint64_t)addr;
    return 0;
}
static int64_t wl_memfd_ftruncate(task_t *t, wl_memfd_t *m,
                                  uint64_t size)
{
    (void)t;
    if (size == 0 || size > 8u * 1024 * 1024)
        return -L_EINVAL; /* native shm object cap, declared */
    if (m->granted)
        return size == m->size ? 0 : -L_EINVAL; /* keymap fd */
    if (m->shm_id != 0)
        return size == m->size ? 0 : -L_EINVAL; /* no resize */
    uint64_t scratch;
    int64_t rc = wl_shm_info_scratch(&scratch);
    if (rc < 0)
        return linux_err(rc);
    rc = sys_shm_create(size, scratch);
    if (rc >= 0) {
        tushi_shm_info_t info;
        if (copy_from_user(&info, scratch, sizeof(info)) != 0)
            rc = -TUSHI_EFAULT;
        else {
            m->shm_id = info.id;
            m->size = size;
            m->map_addr = info.addr; /* shm_create maps it */
        }
    }
    process_munmap(scratch, 4096);
    return rc < 0 ? linux_err(rc) : 0;
}
static int64_t wl_memfd_mmap(task_t *t, wl_memfd_t *m, uint64_t len,
                             uint64_t offset)
{
    (void)t;
    if (m->shm_id == 0)
        return -L_EINVAL; /* ftruncate first, like wl_shm clients */
    if (offset != 0 || len == 0 || len > m->size)
        return -L_EINVAL;
    if (m->map_addr)
        return (int64_t)m->map_addr;
    uint64_t scratch;
    int64_t rc = wl_shm_info_scratch(&scratch);
    if (rc < 0)
        return linux_err(rc);
    /* Granted (keymap) objects are owned by the desktop; the
     * bridge grant is the authority to map them. */
    rc = m->granted
             ? sys_shm_map_granted((uint64_t)m->shm_id, scratch)
             : sys_shm_map_for((uint64_t)m->shm_id, 0, scratch);
    if (rc >= 0) {
        tushi_shm_info_t info;
        if (copy_from_user(&info, scratch, sizeof(info)) != 0)
            rc = -TUSHI_EFAULT;
        else
            m->map_addr = info.addr;
    }
    process_munmap(scratch, 4096);
    return rc < 0 ? linux_err(rc) : (int64_t)m->map_addr;
}


/* Close/dup hooks for memfd fds (called after the fd slot is
 * removed / duplicated). Sockets need none: generic IPC
 * refcounting, and the bridge sees EOF on the server endpoint. */
static void wl_fd_closed(task_t *t, int encoded)
{
    int mi = wl_memfd_index(encoded);
    if (mi >= 0) {
        wl_memfd_t *m = &g_wl_memfds[mi];
        if (m->used && m->owner_tgid == t->tgid &&
            m->owner_proc == t->proc && --m->refs <= 0) {
            if (m->granted)
                sys_shm_unref(m->shm_id); /* bridge grant ref */
            m->used = 0; /* shm object freed by process exit refs */
        }
    }
}
static void wl_fd_duped(task_t *t, int encoded)
{
    int mi = wl_memfd_index(encoded);
    if (mi >= 0 && g_wl_memfds[mi].used &&
        g_wl_memfds[mi].owner_tgid == t->tgid)
        g_wl_memfds[mi].refs++;
}

static int64_t linux_poll(task_t *t, uint64_t user_fds, uint64_t nfds,
                          int64_t timeout_ms, uint64_t user_sigmask)
{
    if (nfds > 64)
        return -L_EINVAL;
    uint64_t old_mask = t->blocked_signals;
    if (user_sigmask) {
        uint64_t mask;
        if (copy_from_user(&mask, user_sigmask, 8) != 0)
            return -L_EFAULT;
        t->blocked_signals = mask;
    }
    int64_t rc;
    uint64_t deadline = timeout_ms < 0
                            ? UINT64_MAX
                            : pit_ticks() +
                                  ((uint64_t)timeout_ms + 9) / 10;
    for (;;) {
        int ready = 0;
        for (uint64_t i = 0; i < nfds; i++) {
            struct { int32_t fd; int16_t events, revents; } pfd;
            if (copy_from_user(&pfd, user_fds + i * 8, 8) != 0) {
                rc = -L_EFAULT;
                goto out;
            }
            int rev;
            if (pfd.fd >= 0 && wl_memfd_of(t, pfd.fd)) {
                rev = 1 | 4; /* POLLIN|POLLOUT */
            } else {
                rev = pfd.fd < 0 ? 0
                                 : fd_poll(t, pfd.fd, pfd.events);
            }
            /* POLLERR/POLLHUP/POLLNVAL are always reported. */
            rev &= pfd.events | 8 | 16 | 32;
            pfd.revents = (int16_t)rev;
            if (copy_to_user(user_fds + i * 8, &pfd, 8) != 0) {
                rc = -L_EFAULT;
                goto out;
            }
            if (rev)
                ready++;
        }
        if (ready > 0) {
            rc = ready;
            goto out;
        }
        if (pit_ticks() >= deadline) {
            rc = 0;
            goto out;
        }
        if (signal_deliverable(t)) {
            rc = -L_EINTR;
            goto out;
        }
        task_sleep(1);
    }
out:
    if (user_sigmask)
        t->blocked_signals = old_mask;
    return rc;
}

static int linux_kill_perm(task_t *t, task_t *dst)
{
    return t->uid == 0 || dst->uid == t->uid || dst == t;
}


/* ---- M12: execve staging (argv/envp kernel copies) ---- */
static mutex_t g_linux_exec_mutex; /* zero-init = mutex_init */
/* Called by process_execve at commit, before entering ring 3:
 * the staging buffers are no longer needed and the success path
 * never returns to unlock here. */
void linux_exec_staging_unlock(void)
{
    /* Owner-checked: process_execve releases staging before
     * de-exec, and the linux_execve failure path unlocks again;
     * the second call must be a no-op, not unlock a new owner. */
    if (g_linux_exec_mutex.owner == task_current())
        mutex_unlock(&g_linux_exec_mutex);
}

static int linux_copy_strvec(uint64_t user_vec, char *buf, int *off,
                             const char **ptrs, int max, int *count)
{
    *count = 0;
    if (!user_vec)
        return 0;
    for (;;) {
        if (*count > max)
            return -L_EINVAL;
        uint64_t uptr = 0;
        if (copy_from_user(&uptr, user_vec + (uint64_t)*count * 8,
                           8) != 0)
            return -L_EFAULT;
        if (!uptr)
            return 0;
        if (*count == max)
            return -L_EINVAL;
        int start = *off;
        for (;;) {
            if (*off >= 8192)
                return -L_EINVAL;
            char c;
            if (copy_from_user(&c,
                               uptr + (uint64_t)(*off - start),
                               1) != 0)
                return -L_EFAULT;
            buf[*off] = c;
            (*off)++;
            if (!c)
                break;
            if (*off - start > 512)
                return -L_EINVAL;
        }
        ptrs[*count] = buf + start;
        (*count)++;
    }
}

static int64_t linux_execve(task_t *t, uint64_t user_path,
                            uint64_t user_argv, uint64_t user_envp)
{
    /* Non-leader check BEFORE the staging mutex (review H3): a
     * sibling thread looping execve must get ENOSYS immediately,
     * never park BLOCKED on the mutex the leader holds through
     * de-exec, where SIGKILL is deferred and de-exec times out
     * after killing the other threads. */
    if (t->is_thread || t->tgid != t->id)
        return -L_ENOSYS;
    char path[128];
    int rc = linux_resolve(t, -100, user_path, path);
    if (rc == -2)
        return -L_ENOENT;
    if (rc != 0)
        return rc;
    mutex_lock(&g_linux_exec_mutex);
    /* Static staging is safe ONLY because every use is under
     * g_linux_exec_mutex and the loader consumes the strings
     * before the mutex is released (review H1 audit). */
    static char strbuf[8192];
    static const char *argv_ptrs[33];
    static const char *envp_ptrs[33];
    int off = 0, argc = 0, envc = 0;
    rc = linux_copy_strvec(user_argv, strbuf, &off, argv_ptrs, 32,
                           &argc);
    if (rc == 0)
        rc = linux_copy_strvec(user_envp, strbuf, &off, envp_ptrs,
                               32, &envc);
    if (rc != 0) {
        mutex_unlock(&g_linux_exec_mutex);
        return rc;
    }
    /* Success never returns; failure leaves the image intact. */
    int erc = process_execve(path, argc, argv_ptrs, envc, envp_ptrs);
    mutex_unlock(&g_linux_exec_mutex);
    return linux_err(erc);
}

/* waitid (M16): P_ALL/P_PID/P_PGID, WEXITED/WSTOPPED/
 * WCONTINUED + WNOHANG, siginfo CLD_* codes. WNOWAIT is
 * EINVAL declared (no peek-without-consume contract). */
static int64_t linux_waitid(task_t *t, uint64_t idtype, uint64_t id,
                            uint64_t user_info, uint64_t options)
{
    if (options & ~(uint64_t)(1 | 2 | 4 | 8))
        return -L_EINVAL;
    if (!(options & (2 | 4 | 8)))
        return -L_EINVAL;
    int sel_kind, sel_id;
    if (idtype == 0) { /* P_ALL */
        sel_kind = WAIT_SEL_ANY;
        sel_id = 0;
    } else if (idtype == 1) { /* P_PID */
        if (id > 0x7fffffffULL)
            return -L_ECHILD;
        sel_kind = WAIT_SEL_PID;
        sel_id = (int)id;
    } else if (idtype == 2) { /* P_PGID: id 0 = caller's group */
        if (id > 0x7fffffffULL)
            return -L_ECHILD;
        sel_kind = WAIT_SEL_PGID;
        sel_id = id ? (int)id : t->pgid;
    } else
        return -L_EINVAL;
    if (user_info && !user_range_writable(user_info, 128))
        return -L_EFAULT;
    int want = ((options & 4) ? WAIT_WANT_EXIT : 0) |
               ((options & 2) ? WAIT_WANT_STOP : 0) |
               ((options & 8) ? WAIT_WANT_CONT : 0);
    for (;;) {
        wait_event_t ev;
        int rc = task_wait_child_peek(t->tgid, sel_kind, sel_id,
                                      want, &ev);
        if (rc < 0)
            return -L_ECHILD;
        if (rc == 1) {
            if (user_info) {
                uint8_t info[128];
                memset(info, 0, sizeof(info));
                int32_t signo = 17; /* SIGCHLD */
                int32_t si_code =
                    ev.kind == WAIT_EV_STOP ? 5 /* CLD_STOPPED */
                    : ev.kind == WAIT_EV_CONT ? 6 /* CLD_CONTINUED */
                    : ev.signal ? 2 /* CLD_KILLED */
                                : 1; /* CLD_EXITED */
                int32_t si_pid = ev.child_pid;
                int32_t si_uid = ev.uid; /* child's uid */
                int32_t si_status =
                    ev.kind == WAIT_EV_EXIT && !ev.signal
                        ? (ev.code & 0xff)
                        : ev.signal;
                memcpy(info + 0, &signo, 4);
                memcpy(info + 8, &si_code, 4);
                memcpy(info + 16, &si_pid, 4);
                memcpy(info + 20, &si_uid, 4);
                memcpy(info + 24, &si_status, 4);
                if (copy_to_user(user_info, info,
                                 sizeof(info)) != 0) {
                    task_wait_child_abort(&ev);
                    return -L_EFAULT; /* status not lost */
                }
            }
            if (task_wait_child_commit(&ev) != 0)
                continue; /* raced a transition: re-peek */
            return 0;
        }
        if (options & 1) { /* WNOHANG: zeroed siginfo */
            if (user_info) {
                uint8_t info[128];
                memset(info, 0, sizeof(info));
                if (copy_to_user(user_info, info,
                                 sizeof(info)) != 0)
                    return -L_EFAULT;
            }
            return 0;
        }
        if (signal_deliverable(t))
            return -L_EINTR;
        task_sleep(1);
    }
}

static int64_t linux_prctl(task_t *t, uint64_t option, uint64_t a2)
{
    switch (option) {
    case 15: { /* PR_SET_NAME */
        char name[TASK_NAME_MAX];
        memset(name, 0, sizeof(name)); /* GET_NAME must not leak
                                          kernel stack (review) */
        int i = 0;
        for (; i < TASK_NAME_MAX - 1; i++) {
            char c;
            if (copy_from_user(&c, a2 + (uint64_t)i, 1) != 0)
                return -L_EFAULT;
            name[i] = c;
            if (!c)
                break;
        }
        name[TASK_NAME_MAX - 1] = '\0';
        memcpy(t->name, name, TASK_NAME_MAX);
        return 0;
    }
    case 16: { /* PR_GET_NAME: 16 bytes */
        if (copy_to_user(a2, t->name, TASK_NAME_MAX) != 0)
            return -L_EFAULT;
        return 0;
    }
    case 3: /* PR_GET_DUMPABLE */
        return t->dumpable;
    case 4: /* PR_SET_DUMPABLE */
        if (a2 > 1)
            return -L_EINVAL;
        t->dumpable = (int)a2;
        return 0;
    case 38: /* PR_SET_NO_NEW_PRIVS: execve clears caps and no
                setuid bit is never honoured at exec (M14), so no
                new privileges can be
                gained across exec; spawn_ex cap grants are
                refused too. Irreversible, as Linux. */
        if (a2 != 1)
            return -L_EINVAL;
        t->no_new_privs = 1;
        return 0;
    case 39: /* PR_GET_NO_NEW_PRIVS */
        return t->no_new_privs;
    default:
        return -L_EINVAL;
    }
}

/* struct statx (256 bytes): basic stats mask including real
 * atime/mtime/ctime; no birth time is stored, so STATX_BTIME
 * stays out of the mask and the field zero (honest). */
static int64_t linux_statx_fill(const tushi_stat_t *st, uint64_t mode,
                                uint64_t user_buf)
{
    uint8_t buf[256];
    memset(buf, 0, sizeof(buf));
    uint32_t mask = 0x000007ffu; /* STATX_BASIC_STATS */
    uint32_t blksize = 4096;
    uint32_t nlink = 1;
    uint32_t uid = st->owner_uid, gid = st->owner_gid;
    uint16_t m16 = (uint16_t)mode;
    uint64_t ino = st->inode;
    uint64_t size = st->size;
    uint64_t blocks = (st->size + 511) / 512;
    uint32_t dev_major = st->rdev >> 8, dev_minor = st->rdev & 0xff;
    if (!st->rdev) {
        dev_major = 0;
        dev_minor = 1; /* root fs */
    }
    memcpy(buf + 0, &mask, 4);
    memcpy(buf + 4, &blksize, 4);
    memcpy(buf + 16, &nlink, 4);
    memcpy(buf + 20, &uid, 4);
    memcpy(buf + 24, &gid, 4);
    memcpy(buf + 28, &m16, 2);
    memcpy(buf + 32, &ino, 8);
    memcpy(buf + 40, &size, 8);
    memcpy(buf + 48, &blocks, 8);
    /* struct statx_timestamp { i64 sec; u32 nsec; i32 pad } */
    memcpy(buf + 64, &st->atime_sec, 8);  /* stx_atime */
    memcpy(buf + 72, &st->atime_nsec, 4);
    /* stx_btime at 80: not stored, zero, mask excludes it */
    memcpy(buf + 96, &st->ctime_sec, 8);  /* stx_ctime */
    memcpy(buf + 104, &st->ctime_nsec, 4);
    memcpy(buf + 112, &st->mtime_sec, 8); /* stx_mtime */
    memcpy(buf + 120, &st->mtime_nsec, 4);
    memcpy(buf + 136, &dev_major, 4);
    memcpy(buf + 140, &dev_minor, 4);
    uint32_t rdev_major = st->rdev >> 8;
    uint32_t rdev_minor = st->rdev & 0xff;
    memcpy(buf + 144, &rdev_major, 4); /* stx_rdev_major */
    memcpy(buf + 148, &rdev_minor, 4);
    if (copy_to_user(user_buf, buf, sizeof(buf)) != 0)
        return -L_EFAULT;
    return 0;
}

/* CLOCK_REALTIME from the VFS anchored realtime (RTC at first
 * read + PIT elapsed, monotonic, 10 ms grain): the same clock
 * that stamps TushiFS timestamps, so clock_gettime and file
 * mtimes are coherent. Shared by clock_gettime/gettimeofday/
 * clock_nanosleep/timerfd. */
static void linux_realtime_ts(uint64_t ts[2])
{
    int64_t sec;
    uint32_t nsec;
    vfs_realtime_now(&sec, &nsec);
    ts[0] = (uint64_t)sec;
    ts[1] = nsec;
}

/* ---- utimensat/futimens/utimes/utime (real TushiFS times) ----
 * futimens has no syscall of its own: libc calls
 * utimensat(fd, NULL, times, 0). (348 was mislabelled futimens
 * in the docs; it is not a futimens number and stays ENOSYS.) */
#define L_UTIME_OMIT 1073741822LL
#define L_UTIME_NOW 1073741823LL

/* Parse struct timespec times[2] (or NULL = both now) into
 * VFS_TIME_* modes. Returns 0 or -L_EINVAL/-L_EFAULT. */
static int linux_utimens_parse(uint64_t user_times,
                               int *am, tushifs_time_t *a,
                               int *mm, tushifs_time_t *m)
{
    if (!user_times) {
        *am = *mm = VFS_TIME_NOW;
        return 0;
    }
    int64_t ts[4];
    if (copy_from_user(ts, user_times, sizeof(ts)) != 0)
        return -L_EFAULT;
    int *modes[2] = {am, mm};
    tushifs_time_t *vals[2] = {a, m};
    for (int i = 0; i < 2; i++) {
        int64_t nsec = ts[i * 2 + 1];
        if (nsec == L_UTIME_OMIT) {
            *modes[i] = VFS_TIME_KEEP;
        } else if (nsec == L_UTIME_NOW) {
            *modes[i] = VFS_TIME_NOW;
        } else if (nsec >= 0 && nsec < 1000000000LL) {
            *modes[i] = VFS_TIME_SET;
            vals[i]->sec = ts[i * 2];
            vals[i]->nsec = (uint32_t)nsec;
        } else {
            return -L_EINVAL;
        }
    }
    return 0;
}

/* Parse struct timeval times[2] (utimes/futimesat). */
static int linux_utimes_parse(uint64_t user_times,
                              int *am, tushifs_time_t *a,
                              int *mm, tushifs_time_t *m)
{
    if (!user_times) {
        *am = *mm = VFS_TIME_NOW;
        return 0;
    }
    int64_t tv[4];
    if (copy_from_user(tv, user_times, sizeof(tv)) != 0)
        return -L_EFAULT;
    if (tv[1] < 0 || tv[1] >= 1000000LL ||
        tv[3] < 0 || tv[3] >= 1000000LL)
        return -L_EINVAL;
    *am = *mm = VFS_TIME_SET;
    a->sec = tv[0];
    a->nsec = (uint32_t)tv[1] * 1000u;
    m->sec = tv[2];
    m->nsec = (uint32_t)tv[3] * 1000u;
    return 0;
}

static int64_t linux_utimens_fd(task_t *t, int64_t fdarg,
                                int am, const tushifs_time_t *a,
                                int mm, const tushifs_time_t *m)
{
    int fd = linux_fd_arg(t, (uint64_t)fdarg);
    if (fd < 0)
        return fd;
    int v = fd_pin(t, fd, NULL);
    if (v == FD_CLOSED)
        return -L_EBADF;
    if (v < 0) { /* console/pipe/socket: no inode times */
        fd_unpin(v);
        return -L_EINVAL;
    }
    int64_t rc = vfs_utimens_idx(t, v, am, a, mm, m);
    fd_unpin(v);
    return linux_err(rc);
}

static int64_t linux_utimens_common(task_t *t, int64_t dirfd,
                                    uint64_t user_path,
                                    int follow, int empty_path,
                                    int am, const tushifs_time_t *a,
                                    int mm, const tushifs_time_t *m)
{
    if (!user_path) { /* futimens form: fd is the target */
        if (dirfd == -100)
            return -L_EINVAL;
        return linux_utimens_fd(t, dirfd, am, a, mm, m);
    }
    char path[128];
    int rc = linux_resolve(t, dirfd, user_path, path);
    if (rc == -2) { /* empty path */
        if (empty_path && dirfd >= 0)
            return linux_utimens_fd(t, dirfd, am, a, mm, m);
        return -L_ENOENT;
    }
    if (rc != 0)
        return rc;
    return linux_err(vfs_utimens_path(t, path, follow,
                                      am, a, mm, m));
}

/* ---- track D: IPC/socket syscall helpers ---- */
static uint64_t linux_realtime_now_ns(void)
{
    uint64_t ts[2];
    linux_realtime_ts(ts);
    return ts[0] * 1000000000ULL + ts[1];
}

/* Pin the fd object; returns 0 and *encoded_out, or -L_EBADF. */
static int linux_pin_fd(task_t *t, uint64_t fdarg, int *encoded_out,
                        int *flags_out)
{
    int fd = linux_fd_arg(t, fdarg);
    if (fd < 0)
        return fd;
    int v = fd_pin(t, fd, flags_out);
    if (v == FD_CLOSED)
        return -L_EBADF;
    *encoded_out = v;
    return 0;
}

/* Copy a sockaddr from user into buf[128], absolutising a
 * relative unix path against the cwd. Returns length or -errno. */
static int linux_copy_sockaddr_in(task_t *t, uint64_t user_addr,
                                  uint64_t addrlen, uint8_t *buf)
{
    if (addrlen < 2 || addrlen > 128)
        return -L_EINVAL;
    if (copy_from_user(buf, user_addr, addrlen) != 0)
        return -L_EFAULT;
    int family = buf[0] | (buf[1] << 8);
    if (family == 1 && addrlen > 2 && buf[2] != 0 && buf[2] != '/') {
        char raw[108];
        uint32_t n = (uint32_t)addrlen - 2;
        if (n > sizeof(raw) - 1)
            return -36; /* ENAMETOOLONG */
        uint32_t i = 0;
        for (; i < n && buf[2 + i]; i++)
            raw[i] = (char)buf[2 + i];
        raw[i] = '\0';
        if (i == 0)
            return -L_EINVAL;
        char base[128], abs[128];
        int rc = vfs_cwd_base(t, base, sizeof(base));
        if (rc != 0)
            return (int)linux_err(rc);
        if (tushi_path_resolve(base, raw, abs, sizeof(abs)) != 0)
            return -36;
        uint32_t alen = 0;
        while (abs[alen])
            alen++;
        if (alen + 3 > 128)
            return -36;
        buf[0] = 1;
        buf[1] = 0;
        memcpy(buf + 2, abs, alen + 1);
        return (int)(alen + 3);
    }
    return (int)addrlen;
}

/* Copy a sockaddr back out; *user_len_ptr receives the true
 * length even when truncated, like Linux. */
static int linux_copy_sockaddr_out(uint64_t user_addr,
                                   uint64_t user_len_ptr,
                                   const uint8_t *buf, uint32_t len)
{
    if (!user_addr)
        return 0;
    if (!user_len_ptr)
        return -L_EFAULT;
    uint32_t cap;
    if (copy_from_user(&cap, user_len_ptr, 4) != 0)
        return -L_EFAULT;
    uint32_t n = len < cap ? len : cap;
    if (n && copy_to_user(user_addr, buf, n) != 0)
        return -L_EFAULT;
    if (copy_to_user(user_len_ptr, &len, 4) != 0)
        return -L_EFAULT;
    return 0;
}

static int linux_fd_flags_from(uint64_t flags, uint64_t allowed,
                               int *fd_flags_out)
{
    if (flags & ~allowed)
        return -L_EINVAL;
    int f = 0;
    if (flags & 04000) /* NONBLOCK */
        f |= FD_FLAG_NONBLOCK;
    if (flags & 02000000) /* CLOEXEC */
        f |= FD_FLAG_CLOEXEC;
    *fd_flags_out = f;
    return 0;
}

/* select/pselect6: fd_set is 128 bytes; our fd table is 32, so
 * bits at/above TASK_FD_MAX naming an fd are EBADF, as is any
 * closed fd in the sets (checked once up front, like Linux). */
static int64_t linux_select(task_t *t, uint64_t nfds_arg,
                            uint64_t user_r, uint64_t user_w,
                            uint64_t user_e, uint64_t user_timeout,
                            int is_pselect, uint64_t user_sigmask,
                            uint64_t sigsetsize)
{
    if ((int64_t)nfds_arg < 0 || nfds_arg > 1024)
        return -L_EINVAL;
    int nfds = (int)nfds_arg;
    uint8_t sets[3][128];
    uint64_t users[3] = {user_r, user_w, user_e};
    memset(sets, 0, sizeof(sets));
    for (int s = 0; s < 3; s++) {
        if (!users[s])
            continue;
        if (!user_range_writable(users[s], 128))
            return -L_EFAULT;
        if (copy_from_user(sets[s], users[s], 128) != 0)
            return -L_EFAULT;
    }
    for (int fd = 0; fd < 1024; fd++) {
        int in = 0;
        for (int s = 0; s < 3; s++)
            if (sets[s][fd / 8] & (1u << (fd % 8)))
                in = 1;
        if (!in)
            continue;
        if (fd >= nfds)
            continue; /* bits beyond nfds are ignored */
        if (fd >= TASK_FD_MAX || !fd_is_valid(t, fd))
            return -L_EBADF;
    }
    int64_t timeout_ms = -1;
    if (user_timeout) {
        uint64_t ts[2];
        if (copy_from_user(ts, user_timeout, 16) != 0)
            return -L_EFAULT;
        if ((int64_t)ts[0] < 0)
            return -L_EINVAL;
        if (is_pselect) {
            if (ts[1] >= 1000000000ULL)
                return -L_EINVAL;
            timeout_ms = ts[0] > 1000000
                             ? 1000000000LL
                             : (int64_t)(ts[0] * 1000 +
                                         ts[1] / 1000000ULL);
        } else {
            if (ts[1] >= 1000000ULL)
                return -L_EINVAL;
            timeout_ms = ts[0] > 1000000
                             ? 1000000000LL
                             : (int64_t)(ts[0] * 1000 +
                                         ts[1] / 1000ULL);
        }
    }
    uint64_t old_mask = t->blocked_signals;
    if (is_pselect && user_sigmask) {
        if (sigsetsize != 8)
            return -L_EINVAL;
        uint64_t mask;
        if (copy_from_user(&mask, user_sigmask, 8) != 0)
            return -L_EFAULT;
        t->blocked_signals = mask;
    }
    uint64_t deadline = timeout_ms < 0
                            ? UINT64_MAX
                            : pit_ticks() +
                                  ((uint64_t)timeout_ms + 9) / 10;
    int64_t rc;
    for (;;) {
        uint8_t out[3][128];
        memset(out, 0, sizeof(out));
        int ready = 0;
        int scan = nfds < TASK_FD_MAX ? nfds : TASK_FD_MAX;
        for (int fd = 0; fd < scan; fd++) {
            int want_r = (sets[0][fd / 8] >> (fd % 8)) & 1;
            int want_w = (sets[1][fd / 8] >> (fd % 8)) & 1;
            int want_e = (sets[2][fd / 8] >> (fd % 8)) & 1;
            if (!want_r && !want_w && !want_e)
                continue;
            int rev = fd_poll(t, fd, 1 | 2 | 4);
            if (want_r && (rev & (1 | 16 | 8))) {
                out[0][fd / 8] |= (uint8_t)(1u << (fd % 8));
                ready++;
            }
            if (want_w && (rev & (4 | 8))) {
                out[1][fd / 8] |= (uint8_t)(1u << (fd % 8));
                ready++;
            }
            if (want_e && (rev & (2 | 8))) {
                out[2][fd / 8] |= (uint8_t)(1u << (fd % 8));
                ready++;
            }
        }
        if (ready > 0 || pit_ticks() >= deadline) {
            for (int s = 0; s < 3; s++)
                if (users[s] &&
                    copy_to_user(users[s], out[s], 128) != 0) {
                    rc = -L_EFAULT;
                    goto out;
                }
            rc = ready;
            goto out;
        }
        if (signal_deliverable(t)) {
            rc = -L_EINTR;
            goto out;
        }
        task_sleep(1);
    }
out:
    if (is_pselect && user_sigmask)
        t->blocked_signals = old_mask;
    return rc;
}

/* statfs/fstatfs (137/138, SWARM2 track E; sed-sys probed
 * statfs and got ENOSYS in track C): fill the x86-64
 * struct statfs (120 bytes) with the real TushiFS geometry
 * of the single root mount. f_type is our own magic
 * ("TUSH"), f_bsize/f_frsize the 4096-byte block, blocks are
 * data blocks, free blocks/inodes are counted for real
 * (bitmap accounting + inode-table scan), f_namelen the
 * 48-byte TushiFS name limit, flags ST_NOSUID|ST_NODEV
 * (setuid never honoured at exec, /dev is synthetic). */
#define TUSHIFS_STATFS_MAGIC 0x54555348ULL /* "TUSH" */
static int64_t linux_statfs_fill(uint64_t user_buf)
{
    tushifs_t *fs = vfs_root_fs();
    if (!fs)
        return -L_EIO;
    uint64_t files = 0, ffree = 0;
    vfs_lock();
    uint64_t blocks = tushifs_total_blocks(fs);
    uint64_t bfree = tushifs_free_blocks(fs);
    int rc = tushifs_inode_counts(fs, &files, &ffree);
    vfs_unlock();
    if (rc != 0)
        return -L_EIO;
    uint64_t out[15];
    memset(out, 0, sizeof(out));
    out[0] = TUSHIFS_STATFS_MAGIC; /* f_type */
    out[1] = 4096;                 /* f_bsize */
    out[2] = blocks;               /* f_blocks */
    out[3] = bfree;                /* f_bfree */
    out[4] = bfree;                /* f_bavail (no reserve) */
    out[5] = files;                /* f_files */
    out[6] = ffree;                /* f_ffree */
    /* out[7] f_fsid = 0 (single mount) */
    out[8] = 48;                   /* f_namelen */
    out[9] = 4096;                 /* f_frsize */
    out[10] = 2 | 4;               /* f_flags ST_NOSUID|ST_NODEV */
    if (copy_to_user(user_buf, out, sizeof(out)) != 0)
        return -L_EFAULT;
    return 0;
}

static int64_t linux_dispatch(syscall_frame_t *f)
{
    task_t *t = task_current();
    uint64_t num = f->rax;
    uint64_t a1 = f->rdi, a2 = f->rsi, a3 = f->rdx;
    uint64_t a4 = f->r10, a5 = f->r8, a6 = f->r9;
    (void)a6;
    switch (num) {
    case 0: { /* read */
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return fd;
        {
            wl_memfd_t *m = wl_memfd_of(t, fd);
            if (m) {
                if (!m->map_addr || m->offset >= m->size)
                    return 0;
                uint64_t n = a3;
                if (n > m->size - m->offset)
                    n = m->size - m->offset;
                if (copy_to_user(a2, (const void *)(uintptr_t)
                                         (m->map_addr + m->offset),
                                 n) != 0)
                    return -L_EFAULT;
                m->offset += n;
                return (int64_t)n;
            }
        }
        return linux_err(sys_read((uint64_t)fd, a2,
                                  a3 > TUSHI_SYSCALL_MAX_TRANSFER
                                      ? TUSHI_SYSCALL_MAX_TRANSFER
                                      : a3));
    }
    case 1: { /* write */
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return fd;
        /* IPC objects are single-shot: write_all looping would
         * re-add an eventfd counter or split a datagram. */
        int v = fd_pin(t, fd, NULL);
        int is_ipc = FD_IS_IPC(v);
        fd_unpin(v);
        if (is_ipc) {
            int64_t rc = linux_err(sys_write(
                (uint64_t)fd, a2,
                a3 > TUSHI_SYSCALL_MAX_TRANSFER
                    ? TUSHI_SYSCALL_MAX_TRANSFER
                    : a3));
            if (rc > 0)
                wl_bridge_pump();
            return rc;
        }
        wl_memfd_t *m = wl_memfd_of(t, fd);
        if (m) {
            if (!m->map_addr)
                return -L_EINVAL;
            if (m->offset >= m->size)
                return -L_ENOSPC;
            uint64_t n = a3;
            if (n > m->size - m->offset)
                n = m->size - m->offset;
            if (copy_from_user((void *)(uintptr_t)
                                   (m->map_addr + m->offset),
                               a2, n) != 0)
                return -L_EFAULT;
            m->offset += n;
            return (int64_t)n;
        }
        return linux_write_all((uint64_t)fd, a2, a3);
    }
    case 2: /* open */
        return linux_open_at(t, -100, a1, a2, a3);
    case 3: { /* close */
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return fd;
        int encoded = wl_fd_encoded(t, fd);
        int64_t rc = linux_err(fd_close(t, fd));
        if (rc == 0)
            wl_fd_closed(t, encoded);
        return rc;
    }
    case 4: /* stat */
        return linux_stat_common(a1, a2, 0, 0, 1);
    case 5: { /* fstat */
        int fd = linux_fd_arg(t, a1);
        if (fd >= 0 && wl_memfd_of(t, fd)) {
            tushi_stat_t st;
            memset(&st, 0, sizeof(st));
            st.perms = 0600;
            st.owner_uid = (uint32_t)t->uid;
            st.owner_gid = (uint32_t)t->gid;
            wl_memfd_t *m = wl_memfd_of(t, fd);
            st.size = m->size;
            st.inode = 2000 + (uint64_t)(m - g_wl_memfds);
            return linux_stat_fill(&st, 0100000u | 0600, a2);
        }
        return linux_stat_common(0, a2, 1, a1, 1);
    }
    case 6: /* lstat: final symlink not followed (M14) */
        return linux_stat_common(a1, a2, 0, 0, 0);
    case 7: /* poll */
        return linux_poll(t, a1, a2, (int64_t)(int32_t)a3, 0);
    case 8: { /* lseek */
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return fd;
        wl_memfd_t *m = wl_memfd_of(t, fd);
        if (m) {
            int64_t base = a3 == 0 ? 0
                           : a3 == 1 ? (int64_t)m->offset
                           : a3 == 2 ? (int64_t)m->size
                                     : -1;
            if (base < 0 || base + (int64_t)a2 < 0)
                return -L_EINVAL;
            m->offset = (uint64_t)(base + (int64_t)a2);
            return (int64_t)m->offset;
        }
        return linux_err(fd_seek(t, fd, (int64_t)a2, (int)a3));
    }
    case 9: { /* mmap (M13: MAP_FIXED/NOREPLACE for ld-musl) */
        uint64_t len = a2, prot = a3, flags = a4;
        if (flags & 0x01) { /* MAP_SHARED: memfd (Wayland) or
                               regular file page cache (M16) */
            if (flags & 0x20)
                return -L_ENOSYS; /* MAP_SHARED|ANON declared */
            if (flags & ~(uint64_t)(0x01 | 0x10 | 0x100000))
                return -L_EINVAL;
            if (flags & (0x10 | 0x100000))
                return -L_ENOSYS; /* SHARED|FIXED declared */
            int mfd = linux_fd_arg(t, a5);
            if (mfd < 0)
                return -L_EBADF;
            if (prot & ~7ULL)
                return -L_EINVAL;
            wl_memfd_t *m = wl_memfd_of(t, mfd);
            if (m)
                return wl_memfd_mmap(t, m, len, a6);
            uint64_t nprot = 0;
            if (prot & 1)
                nprot |= TUSHI_PROT_READ;
            if (prot & 2)
                nprot |= TUSHI_PROT_WRITE;
            if (prot & 4)
                nprot |= TUSHI_PROT_EXEC;
            int64_t r = process_mmap_shared_file(mfd, a6, len,
                                                 nprot);
            return r < 0 ? linux_err(r) : r;
        }
        if (!(flags & 0x02)) /* MAP_PRIVATE required */
            return -L_EINVAL;
        if (flags & ~(uint64_t)(0x02 | 0x10 | 0x20 | 0x800 |
                                0x1000 | 0x2000 | 0x4000 |
                                0x8000 | 0x20000 | 0x100000))
            return -L_EINVAL; /* unknown flag: PRIVATE/FIXED/
                                 ANON/DENYWRITE/EXECUTABLE/
                                 LOCKED/NORESERVE/POPULATE/
                                 STACK/FIXED_NOREPLACE accepted;
                                 NORESERVE/POPULATE/STACK/LOCKED
                                 are advisory here (pages are
                                 always committed present,
                                 declared). DENYWRITE/EXECUTABLE
                                 (glibc ld-linux MAP_COPY segment
                                 mappings, SWARM track C): the
                                 mapping is a private copy, so
                                 writes never reach the file;
                                 deny-write enforcement on the
                                 file itself is NOT modelled,
                                 declared. */
        if (prot & ~(uint64_t)7)
            return -L_EINVAL; /* PROT_GROWS* unsupported */
        uint64_t nprot = 0;
        if (prot & 1)
            nprot |= TUSHI_PROT_READ;
        if (prot & 2)
            nprot |= TUSHI_PROT_WRITE;
        if (prot & 4)
            nprot |= TUSHI_PROT_EXEC;
        int fd = -1;
        if (!(flags & 0x20) && linux_fd_arg(t, a5) >= 0 &&
            wl_fd_is_wl(t, linux_fd_arg(t, a5)))
            return -L_ENOSYS; /* MAP_PRIVATE on memfd */
        if (!(flags & 0x20)) { /* file-backed private copy;
                                   kind checked on the pinned
                                   object in process.c (H1) */
            fd = linux_fd_arg(t, a5);
            if (fd < 0)
                return -L_EBADF;
            if (a6 & 4095)
                return -L_EINVAL;
        }
        int64_t r = process_mmap_linux(a1, len, nprot,
                                       (flags & 0x10) != 0,
                                       (flags & 0x100000) != 0,
                                       fd, a6);
        if (r < 0) {
            /* Rate-limited (review M13 LOW): a failing-mmap
             * loop must not flood the serial console. */
            static uint64_t mmap_fail_count;
            uint64_t n = ++mmap_fail_count;
            if (n <= 32 || (n & 1023) == 0)
                klog(LOG_WARN, "linux",
                     "mmap fail pid=%u addr=%x len=%u prot=%u "
                     "flags=%x rc=%d (count=%u)",
                     (uint64_t)t->id, a1, len, prot, flags, r, n);
        }
        return r < 0 ? linux_err(r) : r;
    }
    case 10: { /* mprotect */
        uint64_t nprot = 0;
        if (a3 & 1)
            nprot |= TUSHI_PROT_READ;
        if (a3 & 2)
            nprot |= TUSHI_PROT_WRITE;
        if (a3 & 4)
            nprot |= TUSHI_PROT_EXEC;
        return linux_err(process_mprotect(a1, a2, nprot));
    }
    case 11: { /* munmap */
        for (int i = 0; i < WL_MEMFD_MAX; i++) {
            wl_memfd_t *m = &g_wl_memfds[i];
            if (m->used && m->owner_tgid == t->tgid &&
                m->owner_proc == t->proc && m->map_addr &&
                a1 == m->map_addr) {
                int64_t rc = sys_shm_unmap(a1);
                if (rc >= 0)
                    m->map_addr = 0;
                return linux_err(rc);
            }
        }
        return linux_err(process_munmap(a1, a2));
    }
    case 26: { /* msync (M16): writeback of MAP_SHARED pages */
        if (a3 & ~(uint64_t)(1 | 2 | 4))
            return -L_EINVAL;
        if ((a3 & 1) && (a3 & 4))
            return -L_EINVAL; /* MS_ASYNC|MS_SYNC */
        return linux_err(process_msync(a1, a2));
    }
    case 12: /* brk */
        return process_brk(a1);
    case 13: { /* rt_sigaction */
        int sig = (int)a1;
        if (sig < 1 || sig > 31 || a4 != 8)
            return -L_EINVAL;
        if (sig == 9 || sig == 19)
            return -L_EINVAL; /* KILL/STOP cannot be caught */
        process_t *p = t->proc;
        if (a3) {
            uint64_t old[4] = {p->sigactions[sig].handler,
                               p->sigactions[sig].flags,
                               p->sigactions[sig].restorer,
                               p->sigactions[sig].mask};
            if (copy_to_user(a3, old, sizeof(old)) != 0)
                return -L_EFAULT;
        }
        if (a2) {
            uint64_t act[4];
            if (copy_from_user(act, a2, sizeof(act)) != 0)
                return -L_EFAULT;
            if (act[0] > 1 && !tushi_user_range_ok(act[0], 1))
                return -L_EINVAL;
            p->sigactions[sig].handler = act[0];
            p->sigactions[sig].flags = act[1];
            p->sigactions[sig].restorer =
                (act[1] & 0x04000000ULL) ? act[2] : 0;
            p->sigactions[sig].mask = act[3];
        }
        return 0;
    }
    case 14: { /* rt_sigprocmask */
        if (a4 != 8)
            return -L_EINVAL;
        if (a3 && copy_to_user(a3, &t->blocked_signals, 8) != 0)
            return -L_EFAULT;
        if (a2) {
            uint64_t set;
            if (copy_from_user(&set, a2, 8) != 0)
                return -L_EFAULT;
            set &= ~((1ULL << 8) | (1ULL << 18)); /* KILL/STOP */
            switch (a1) {
            case 0: t->blocked_signals |= set; break;
            case 1: t->blocked_signals &= ~set; break;
            case 2: t->blocked_signals = set; break;
            default: return -L_EINVAL;
            }
        }
        return 0;
    }
    case 15: /* rt_sigreturn */
        return signal_sigreturn(f);
    case 16: { /* ioctl */
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return fd;
        if (a2 == 0x5413) { /* TIOCGWINSZ: serial console 80x24 */
            int v = fd_pin(t, fd, NULL);
            int is_console = FD_IS_CONSOLE(v) ||
                             (v >= 0 && vfs_fd_is_tty_idx(v));
            fd_unpin(v);
            if (!is_console)
                return -L_ENOTTY;
            uint16_t ws[4] = {24, 80, 0, 0};
            if (copy_to_user(a3, ws, sizeof(ws)) != 0)
                return -L_EFAULT;
            return 0;
        }
        if (a2 == 0x541B) { /* FIONREAD */
            int64_t n = fd_readable(t, fd);
            if (n < 0) {
                int v = fd_pin(t, fd, NULL);
                if (v >= 0 && vfs_fd_is_tty_idx(v))
                    n = serial_rx_available() ? 1 : 0;
                fd_unpin(v);
            }
            if (n < 0)
                return -L_ENOTTY;
            int32_t v = (int32_t)n;
            if (copy_to_user(a3, &v, 4) != 0)
                return -L_EFAULT;
            return 0;
        }
        if (a2 == 0x540F || a2 == 0x5410) {
            /* TIOCGPGRP/TIOCSPGRP (M16 job control on the
             * serial console). tcgetpgrp/tcsetpgrp in musl. */
            int v = fd_pin(t, fd, NULL);
            int is_console = FD_IS_CONSOLE(v) ||
                             (v >= 0 && vfs_fd_is_tty_idx(v));
            fd_unpin(v);
            if (!is_console)
                return -L_ENOTTY;
            if (a2 == 0x540F) {
                int fg = tty_fg_pgrp();
                int32_t out = fg ? fg : t->pgid; /* unclaimed
                    console: caller's group, declared */
                if (copy_to_user(a3, &out, 4) != 0)
                    return -L_EFAULT;
                return 0;
            }
            int32_t want;
            if (copy_from_user(&want, a3, 4) != 0)
                return -L_EFAULT;
            if (want <= 0)
                return -L_EINVAL;
            int exists = 0, same_session = 0;
            for (int i = 0; i < TASK_MAX; i++) {
                task_t *o = task_by_index(i);
                if (o && o->is_user && o->pgid == want &&
                    o->state != TASK_ZOMBIE &&
                    o->state != TASK_REAPING) {
                    exists = 1;
                    if (o->sid == t->sid)
                        same_session = 1;
                }
            }
            if (!exists)
                return -L_ESRCH;
            if (!same_session)
                return -L_EPERM;
            int fg = tty_fg_pgrp();
            if (fg && t->pgid != fg &&
                !signal_blocked_or_ignored(t, 22 /* SIGTTOU */)) {
                /* Background tcsetpgrp: SIGTTOU stops the
                 * caller; the call does not take effect. When
                 * SIGTTOU is blocked/ignored it proceeds
                 * (POSIX). No TOSTOP: termios absent, declared,
                 * so background writes never raise SIGTTOU. */
                signal_send(t, 22);
                return -L_EINTR;
            }
            tty_set_fg_pgrp(want);
            return 0;
        }
        return -L_ENOTTY; /* no termios, honest */
    }
    case 17: /* pread64 */
    case 18: { /* pwrite64 */
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return fd; /* EBADF: not a valid fd at all */
        /* Pin once for the whole transfer (review M13 H1). */
        int idx = fd_pin(t, fd, NULL);
        if (idx == FD_CLOSED)
            return -L_EBADF;
        if (idx < 0) {
            fd_unpin(idx);
            return -L_ESPIPE; /* console/pipe: not seekable */
        }
        if (a3 > TUSHI_SYSCALL_MAX_TRANSFER) {
            fd_unpin(idx);
            return -L_EINVAL;
        }
        if (num == 17) {
            if (!user_range_writable(a2, a3)) {
                fd_unpin(idx);
                return -L_EFAULT;
            }
            uint8_t buf[4096]; /* kernel stack (64 KiB): a static
                                  buffer here was shared unlocked
                                  across processes (review H1) */
            uint64_t done = 0;
            while (done < a3) {
                uint64_t chunk = a3 - done;
                if (chunk > sizeof(buf))
                    chunk = sizeof(buf);
                int64_t got = vfs_pread_idx(idx, buf, chunk,
                                            a4 + done);
                if (got < 0) {
                    fd_unpin(idx);
                    return done ? (int64_t)done : linux_err(got);
                }
                if (got == 0)
                    break;
                if (copy_to_user(a2 + done, buf, (uint64_t)got) != 0) {
                    fd_unpin(idx);
                    return done ? (int64_t)done : -L_EFAULT;
                }
                done += (uint64_t)got;
                if ((uint64_t)got < chunk)
                    break;
            }
            fd_unpin(idx);
            return (int64_t)done;
        }
        /* pwrite (M12): offset does not move. */
        if ((int64_t)a4 < 0) {
            fd_unpin(idx);
            return -L_EINVAL;
        }
        uint8_t wbuf[4096]; /* kernel stack, see pread above */
        uint64_t done = 0;
        while (done < a3) {
            uint64_t chunk = a3 - done;
            if (chunk > sizeof(wbuf))
                chunk = sizeof(wbuf);
            if (copy_from_user(wbuf, a2 + done, chunk) != 0) {
                fd_unpin(idx);
                return done ? (int64_t)done : -L_EFAULT;
            }
            int64_t got = vfs_pwrite_idx(idx, wbuf, chunk,
                                         a4 + done);
            if (got < 0) {
                fd_unpin(idx);
                return done ? (int64_t)done : linux_err(got);
            }
            if (got == 0)
                break;
            done += (uint64_t)got;
            if ((uint64_t)got < chunk)
                break;
        }
        fd_unpin(idx);
        return (int64_t)done;
    }
    case 19: { /* readv */
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return fd;
        if (a3 > 64)
            return -L_EINVAL;
        int64_t total = 0;
        for (uint64_t i = 0; i < a3; i++) {
            uint64_t iov[2];
            if (copy_from_user(iov, a2 + i * 16, 16) != 0)
                return total ? total : -L_EFAULT;
            if (iov[1] == 0)
                continue;
            int64_t r = sys_read((uint64_t)fd, iov[0],
                                 iov[1] > TUSHI_SYSCALL_MAX_TRANSFER
                                     ? TUSHI_SYSCALL_MAX_TRANSFER
                                     : iov[1]);
            if (r < 0)
                return total ? total : linux_err(r);
            total += r;
            if ((uint64_t)r < iov[1])
                break;
        }
        return total;
    }
    case 20: { /* writev */
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return fd;
        if (a3 > 64)
            return -L_EINVAL;
        int64_t total = 0;
        for (uint64_t i = 0; i < a3; i++) {
            uint64_t iov[2];
            if (copy_from_user(iov, a2 + i * 16, 16) != 0)
                return total ? total : -L_EFAULT;
            int64_t r = linux_write_all((uint64_t)fd, iov[0], iov[1]);
            if (r < 0)
                return total ? total : r;
            total += r;
            if ((uint64_t)r < iov[1])
                break;
        }
        if (total > 0)
            wl_bridge_pump();
        return total;
    }
    case 21: { /* access */
        char path[128];
        int rc = linux_resolve(t, -100, a1, path);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        uint32_t need = ((a2 & 4) ? 4u : 0u) | ((a2 & 2) ? 2u : 0u) |
                        ((a2 & 1) ? 1u : 0u);
        return linux_err(vfs_access_path(t, path, need, 1));
    }
    case 22: /* pipe */
    case 293: { /* pipe2 */
        int flags = 0;
        if (num == 293) {
            if (a2 & 04000)
                flags |= FD_FLAG_NONBLOCK;
            if (a2 & 02000000)
                flags |= FD_FLAG_CLOEXEC;
            if (a2 & ~(uint64_t)(04000 | 02000000))
                return -L_EINVAL;
        }
        int fds[2];
        int64_t rc = pipe_create(t, flags, fds);
        if (rc < 0)
            return linux_err(rc);
        int32_t out[2] = {fds[0], fds[1]};
        if (copy_to_user(a1, out, sizeof(out)) != 0) {
            fd_close(t, fds[0]);
            fd_close(t, fds[1]);
            return -L_EFAULT;
        }
        return 0;
    }
    case 24: /* sched_yield */
        task_yield();
        return 0;
    case 32: { /* dup */
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return fd;
        int encoded = wl_fd_encoded(t, fd);
        int64_t rc = linux_err(fd_dup(t, fd, -1, 0, 0));
        if (rc >= 0)
            wl_fd_duped(t, encoded);
        return rc;
    }
    case 33: { /* dup2 */
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return fd;
        if (a2 > 0x7fffffffULL)
            return -L_EINVAL; /* hostile 64-bit newfd (M12 C1) */
        if (a2 >= (uint64_t)process_fd_limit(t))
            return -L_EBADF; /* RLIMIT_NOFILE (review M13 M1) */
        {
            int encoded = wl_fd_encoded(t, fd);
            int target = wl_fd_encoded(t, (int)a2);
            int64_t rc = linux_err(fd_dup(t, fd, (int)a2, 0, 0));
            if (rc >= 0 && a1 != a2) {
                wl_fd_closed(t, target);
                wl_fd_duped(t, encoded);
            }
            return rc;
        }
    }
    case 292: { /* dup3 */
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return fd;
        if (a1 == a2)
            return -L_EINVAL;
        if (a2 > 0x7fffffffULL)
            return -L_EINVAL; /* hostile 64-bit newfd (M12 C1) */
        if (a2 >= (uint64_t)process_fd_limit(t))
            return -L_EBADF; /* RLIMIT_NOFILE (review M13 M1) */
        if (a3 & ~(uint64_t)02000000)
            return -L_EINVAL;
        {
            int encoded = wl_fd_encoded(t, fd);
            int target = wl_fd_encoded(t, (int)a2);
            int64_t rc = linux_err(fd_dup(t, fd, (int)a2, 0,
                                           (a3 & 02000000) != 0));
            if (rc >= 0) {
                wl_fd_closed(t, target);
                wl_fd_duped(t, encoded);
            }
            return rc;
        }
    }
    case 34: /* pause */
        while (!signal_deliverable(t))
            task_sleep(1);
        return -L_EINTR;
    case 35: /* nanosleep */
    case 230: { /* clock_nanosleep, relative + TIMER_ABSTIME */
        uint64_t ts_ptr = num == 35 ? a1 : a3;
        uint64_t rem_ptr = num == 35 ? a2 : a4;
        uint64_t ts[2];
        if (copy_from_user(ts, ts_ptr, 16) != 0)
            return -L_EFAULT;
        if ((int64_t)ts[0] < 0 || ts[1] >= 1000000000ULL)
            return -L_EINVAL;
        uint64_t ticks;
        if (num == 230 && (a2 & 1)) { /* TIMER_ABSTIME */
            if (a2 & ~1ULL)
                return -L_EINVAL;
            uint64_t now_sec, now_nsec;
            if (a1 == 0 || a1 == 5) { /* REALTIME[_COARSE] */
                uint64_t rt[2];
                linux_realtime_ts(rt);
                now_sec = rt[0];
                now_nsec = rt[1];
            } else if (a1 == 1 || a1 == 4 || a1 == 6 ||
                       a1 == 7) { /* MONOTONIC/RAW/COARSE/BOOTTIME:
                                     one tick clock, no suspend
                                     exists to exclude */
                uint64_t pt = pit_ticks();
                now_sec = pt / 100;
                now_nsec = (pt % 100) * 10000000ULL;
            } else {
                return -L_EINVAL;
            }
            if (ts[0] < now_sec ||
                (ts[0] == now_sec && ts[1] <= now_nsec))
                return 0; /* deadline already passed */
            /* Saturate instead of overflowing (review LOW):
             * a huge deadline is the declared 1000 s cap,
             * never a wrapped small sleep. */
            uint64_t delta_sec = ts[0] - now_sec;
            ticks = delta_sec > 100000 ? 100001
                                       : delta_sec * 100;
            if (ticks <= 100000) {
                if (ts[1] >= now_nsec)
                    ticks += (ts[1] - now_nsec) / 10000000ULL;
                else if (ticks >= 100)
                    ticks -= (now_nsec - ts[1]) / 10000000ULL;
            }
        } else {
            if (num == 230) {
                if (!(a1 == 0 || a1 == 1 || a1 == 4 || a1 == 5 ||
                      a1 == 6 || a1 == 7) || (a2 & ~1ULL))
                    return -L_EINVAL;
            }
            ticks = ts[0] > 100000
                        ? 100001 /* saturate, cap below */
                        : ts[0] * 100 + ts[1] / 10000000ULL;
            /* Sub-tick sleeps still yield at least one tick
             * boundary check; zero means return at once. */
            if (ticks == 0 && (ts[0] || ts[1]))
                ticks = 1;
        }
        if (ticks > 100000)
            ticks = 100000; /* 1000 s cap, declared */
        uint64_t deadline = pit_ticks() + ticks;
        while (pit_ticks() < deadline) {
            if (signal_deliverable(t)) {
                if (rem_ptr && !(num == 230 && (a2 & 1))) {
                    uint64_t left = deadline - pit_ticks();
                    uint64_t rem[2] = {left / 100,
                                       (left % 100) * 10000000ULL};
                    copy_to_user(rem_ptr, rem, 16);
                }
                return -L_EINTR;
            }
            uint64_t left = deadline - pit_ticks();
            task_sleep(left > 10 ? 10 : left);
        }
        return 0;
    }
    case 36:   /* getitimer */
    case 38: { /* setitimer: ITIMER_REAL only, declared.
                  Per-process state (review M13 M2). */
        if (a1 != 0)
            return -L_EINVAL; /* VIRTUAL/PROF not modelled */
        process_t *proc = t->proc;
        uint64_t in[4] = {0, 0, 0, 0};
        uint64_t interval = 0, value = 0;
        if (num == 38) {
            if (!a2)
                return -L_EFAULT;
            if (copy_from_user(in, a2, sizeof(in)) != 0)
                return -L_EFAULT;
            /* Negative timeval fields are EINVAL (review LOW),
             * checked before anything is written or armed. */
            if ((int64_t)in[0] < 0 || (int64_t)in[2] < 0 ||
                in[1] >= 1000000 || in[3] >= 1000000)
                return -L_EINVAL;
            /* Saturate absurd seconds instead of overflowing. */
            interval = in[0] > (1ULL << 40) / 100
                           ? (1ULL << 40)
                           : in[0] * 100 + in[1] / 10000;
            value = in[2] > (1ULL << 40) / 100
                        ? (1ULL << 40)
                        : in[2] * 100 + in[3] / 10000;
            if ((in[2] || in[3]) && value == 0)
                value = 1;
        }
        uint64_t old_ptr = num == 38 ? a3 : a2;
        if (num == 36 || old_ptr) {
            uint64_t out[4] = {0, 0, 0, 0};
            if (proc->itimer_deadline) {
                uint64_t left =
                    proc->itimer_deadline > pit_ticks()
                        ? proc->itimer_deadline - pit_ticks() : 0;
                out[2] = left / 100;
                out[3] = (left % 100) * 10000;
            }
            out[0] = proc->itimer_interval / 100;
            out[1] = (proc->itimer_interval % 100) * 10000;
            if (copy_to_user(old_ptr, out, sizeof(out)) != 0)
                return -L_EFAULT;
        }
        if (num == 36)
            return 0;
        proc->itimer_interval = interval;
        proc->itimer_deadline = value ? pit_ticks() + value : 0;
        return 0;
    }
    case 37: { /* alarm: per-process ITIMER_REAL (M13 M2) */
        process_t *proc = t->proc;
        uint64_t prev = 0;
        if (proc->itimer_deadline &&
            proc->itimer_deadline > pit_ticks())
            prev = (proc->itimer_deadline - pit_ticks() + 99) / 100;
        proc->itimer_interval = 0;
        uint64_t secs = a1 > (1ULL << 40) / 100
                            ? (1ULL << 40) / 100 : a1;
        proc->itimer_deadline = secs ? pit_ticks() + secs * 100 : 0;
        return (int64_t)prev;
    }
    case 39: /* getpid */
        return t->tgid;
    case 56: { /* clone */
        uint64_t flags = a1;
        if ((flags & 0x00000100ULL) && /* CLONE_VM */
            (flags & 0x00010000ULL)) { /* + CLONE_THREAD */
            uint64_t known = 0x00000100ULL | /* VM */
                             0x00000200ULL | /* FS */
                             0x00000400ULL | /* FILES: shared
                                                fd table (M13) */
                             0x00000800ULL | /* SIGHAND */
                             0x00010000ULL | /* THREAD */
                             0x00040000ULL | /* SYSVSEM: no SysV
                                                sem undo state
                                                exists to share,
                                                accepting is
                                                exact */
                             0x00080000ULL | /* SETTLS */
                             0x00100000ULL | /* PARENT_SETTID */
                             0x00200000ULL | /* CHILD_CLEARTID */
                             0x00400000ULL | /* DETACHED: no-op
                                                in Linux, musl
                                                pthread sets it */
                             0x01000000ULL;  /* CHILD_SETTID */
            if (flags & ~known & ~0xffULL) {
                static uint64_t clone_bad_count;
                uint64_t n = ++clone_bad_count;
                if (n <= 32 || (n & 1023) == 0)
                    klog(LOG_WARN, "linux",
                         "clone thread flags=%x unsupported "
                         "pid=%u (count=%u)",
                         flags, (uint64_t)t->id, n);
                return -L_ENOSYS;
            }
            if (!a2)
                return -L_EINVAL;
            /* Pre-validate SETTID pointers (review LOW): a bad
             * parent/child tid pointer is EFAULT with NO child
             * created, never a live child plus EFAULT. A sibling
             * munmap racing the later copy can still fault it;
             * that residual is declared. */
            if ((flags & 0x00100000ULL) &&
                !user_range_writable(a3, 4))
                return -L_EFAULT;
            if ((flags & 0x01200000ULL) &&
                !user_range_writable(a4, 4))
                return -L_EFAULT;
            int pid = process_clone_thread(
                f, a2, (flags & 0x00080000ULL) ? a5 : t->fs_base,
                (flags & 0x00200000ULL) ? a4 : 0);
            if (pid < 0) {
                static uint64_t clone_fail_count;
                uint64_t n = ++clone_fail_count;
                if (n <= 32 || (n & 1023) == 0)
                    klog(LOG_WARN, "linux",
                         "clone thread fail pid=%u flags=%x "
                         "rc=%d (count=%u)",
                         (uint64_t)t->id, flags, (int64_t)pid, n);
                return linux_err(pid);
            }
            if (flags & 0x00100000ULL) { /* PARENT_SETTID */
                int32_t v = pid;
                if (copy_to_user(a3, &v, 4) != 0)
                    return -L_EFAULT;
            }
            if (flags & 0x01000000ULL) { /* CHILD_SETTID: same VA,
                                            shared address space */
                int32_t v = pid;
                if (copy_to_user(a4, &v, 4) != 0)
                    return -L_EFAULT;
            }
            return pid;
        }
        /* Fork-shaped clone: plain fork, fork with child stack,
         * and the posix_spawn shape CLONE_VM|CLONE_VFORK|SIGCHLD
         * (eager copy, parent not suspended: declared, same as
         * the vfork syscall). CLONE_VM without VFORK/THREAD
         * would share the address space with a non-thread:
         * ENOSYS honest. */
        uint64_t fork_known = 0x00004000ULL | /* VFORK */
                              0x00100000ULL | /* PARENT_SETTID */
                              0x00200000ULL | /* CHILD_CLEARTID */
                              0x01000000ULL;  /* CHILD_SETTID */
        if (flags & 0x00000100ULL) { /* VM */
            if (!(flags & 0x00004000ULL)) /* without VFORK */
                return -L_ENOSYS;
            fork_known |= 0x00000100ULL;
        }
        if (flags & ~fork_known & ~0xffULL)
            return -L_ENOSYS;
        /* SETTID pre-validation, as the thread shape above:
         * EFAULT before any child exists (review LOW). The
         * child address space is an eager copy, so writability
         * in the parent is writability in the child. */
        if ((flags & 0x00100000ULL) &&
            !user_range_writable(a3, 4))
            return -L_EFAULT;
        if ((flags & 0x01200000ULL) &&
            !user_range_writable(a4, 4))
            return -L_EFAULT;
        if (wl_task_has_wl_fd(t))
            return -L_ENOSYS; /* memfd across fork, declared */
        {
            int pid = process_fork_stack(f, a2);
            if (pid < 0)
                return linux_err(pid);
            if (flags & 0x00100000ULL) {
                int32_t v = pid;
                if (copy_to_user(a3, &v, 4) != 0)
                    return -L_EFAULT;
            }
            if (flags & (0x01000000ULL | 0x00200000ULL)) {
                /* Child-side tid word / clear_tid live in the
                 * child's copied address space. */
                task_t *ct = task_by_pid(pid);
                if (ct) {
                    if (flags & 0x00200000ULL)
                        ct->clear_tid_addr = a4;
                    if (flags & 0x01000000ULL) {
                        int32_t v = pid;
                        process_rw_other(ct, a4, &v, 4, 1);
                    }
                }
            }
            return pid;
        }
    }
    case 57: /* fork */
    case 58: /* vfork: implemented as fork, parent not suspended */
        if (wl_task_has_wl_fd(t))
            return -L_ENOSYS; /* memfd across fork, declared */
        return linux_err(process_fork(f));
    case 59: /* execve (M12) */
        return linux_execve(t, a1, a2, a3);
    case 60: /* exit: this thread only */
        process_close_fds_on_exit(t);
        task_exit((int)a1);
    case 61: /* wait4 */
        return linux_wait4(t, (int64_t)a1, a2, a3, a4);
    case 62: { /* kill (M16: pid 0 = own group, -1 = all
                   permitted except init/self, <-1 = group) */
        int64_t pid = (int64_t)a1;
        if (a2 > 31)
            return -L_EINVAL;
        int sig = (int)a2;
        if (pid > 0) {
            if (pid > 0x7fffffffLL)
                return -L_ESRCH;
            task_t *dst = task_by_pid((int)pid);
            if (!dst || dst->state == TASK_ZOMBIE ||
                dst->state == TASK_REAPING)
                return -L_ESRCH;
            if (!linux_kill_perm(t, dst))
                return -L_EPERM;
            return linux_err(signal_send(dst, sig));
        }
        if (pid < -0x7fffffffLL)
            return -L_ESRCH;
        int want_pgid = pid == 0 ? t->pgid : (int)-pid;
        int found = 0, sent = 0, last_err = 0;
        for (int i = 0; i < TASK_MAX; i++) {
            task_t *dst = task_by_index(i);
            if (!dst || !dst->is_user || dst->is_thread ||
                dst->state == TASK_ZOMBIE ||
                dst->state == TASK_REAPING || dst->id == 1)
                continue;
            if (pid == -1) {
                if (dst->tgid == t->tgid)
                    continue; /* broadcast excludes self */
            } else if (dst->pgid != want_pgid)
                continue;
            found = 1;
            if (!linux_kill_perm(t, dst))
                continue;
            int rc = signal_send(dst, sig);
            if (rc == 0)
                sent++;
            else
                last_err = rc;
        }
        if (!found)
            return -L_ESRCH;
        if (!sent)
            return last_err ? linux_err(last_err) : -L_EPERM;
        return 0;
    }
    case 63: { /* uname */
        char buf[6 * 65];
        memset(buf, 0, sizeof(buf));
        const char *fields[6] = {"TushiOS", "tushi-next", "0.14.0",
                                 "M14", "x86_64", ""};
        for (int i = 0; i < 6; i++) {
            uint64_t n = kstrlen(fields[i]);
            memcpy(buf + i * 65, fields[i], (size_t)n);
        }
        if (copy_to_user(a1, buf, sizeof(buf)) != 0)
            return -L_EFAULT;
        return 0;
    }
    case 72: { /* fcntl */
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return fd;
        switch (a2) {
        case 0: /* F_DUPFD */
        case 1030: { /* F_DUPFD_CLOEXEC */
            if (a3 >= (uint64_t)process_fd_limit(t))
                return -L_EINVAL; /* RLIMIT_NOFILE (M13 M1) */
            int encoded = wl_fd_encoded(t, fd);
            int64_t rc = linux_err(fd_dup(t, fd, -1, (int)a3,
                                          a2 == 1030));
            if (rc >= 0)
                wl_fd_duped(t, encoded);
            return rc;
        }
        case 1:   /* F_GETFD */
        case 2:   /* F_SETFD */
        case 3:   /* F_GETFL */
        case 4: { /* F_SETFL: only O_NONBLOCK is changeable */
            /* Check + flags in one fd_mutex section: a sibling
             * close/reuse cannot make us read or write the
             * flags of a different object (review M13 H1).
             * F_GETFL's vfs_fd_info_idx takes g_fs_mutex:
             * order fd_mutex -> g_fs_mutex, as declared. */
            fd_lock(t);
            int v = t->fds[fd];
            if (v == FD_CLOSED) {
                fd_unlock(t);
                return -L_EBADF;
            }
            int64_t rc = 0;
            if (a2 == 1) {
                rc = (t->fd_flags[fd] & FD_FLAG_CLOEXEC) ? 1 : 0;
            } else if (a2 == 2) {
                if (a3 & 1)
                    t->fd_flags[fd] |= FD_FLAG_CLOEXEC;
                else
                    t->fd_flags[fd] &= ~FD_FLAG_CLOEXEC;
            } else if (a2 == 4) {
                if (a3 & 04000)
                    t->fd_flags[fd] |= FD_FLAG_NONBLOCK;
                else
                    t->fd_flags[fd] &= ~FD_FLAG_NONBLOCK;
                if (v >= 0) /* /dev/tty reads honour it (M14) */
                    vfs_fd_set_nonblock_idx(
                        v, (a3 & 04000) != 0);
            } else {
                int64_t fl = 0;
                if (FD_IS_PIPE(v))
                    fl = FD_PIPE_END(v) == 0 ? 0 : 1;
                else if (FD_IS_IPC(v))
                    fl = 2; /* O_RDWR: event/timer/signal/epoll/sock */
                else if (FD_IS_CONSOLE(v))
                    fl = v == FD_CONSOLE_BASE ? 0 : 1;
                else {
                    int info = vfs_fd_info_idx(v);
                    if (info < 0) {
                        fd_unlock(t);
                        return -L_EBADF;
                    }
                    fl = (info & 3) == 3 ? 2 : (info & 2) ? 1 : 0;
                    if (info & 8)
                        fl |= 02000; /* O_APPEND */
                }
                if (t->fd_flags[fd] & FD_FLAG_NONBLOCK)
                    fl |= 04000;
                if (t->fd_flags[fd] & FD_FLAG_PATH)
                    fl |= 010000000; /* O_PATH */
                rc = fl;
            }
            fd_unlock(t);
            return rc;
        }
        case 5: /* F_GETLK */
        case 6: /* F_SETLK */
        case 7: /* F_SETLKW: POSIX byte-range locks (SQLite) */
            return linux_fcntl_lock(t, fd, (int)a2, a3);
        default:
            return -L_ENOSYS;
        }
    }
    case 79: { /* getcwd: identity-validated cwd (review M2);
                  a deleted/replaced cwd is ENOENT like Linux */
        char cwd[128];
        int rc = vfs_cwd_base(t, cwd, sizeof(cwd));
        if (rc != 0)
            return linux_err(rc);
        uint64_t n = kstrlen(cwd) + 1;
        if (a2 < n)
            return -34; /* ERANGE */
        if (copy_to_user(a1, cwd, n) != 0)
            return -L_EFAULT;
        return (int64_t)n;
    }
    case 80: { /* chdir: captures cwd identity, shared by all
                  threads of the process (review M2) */
        char path[128];
        int rc = linux_resolve(t, -100, a1, path);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        return linux_err(vfs_cwd_set(t, path));
    }
    case 81: { /* fchdir */
        char path[128];
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return fd;
        int v = fd_pin(t, fd, NULL);
        if (v == FD_CLOSED)
            return -L_EBADF;
        if (v < 0) {
            fd_unpin(v);
            return -L_ENOTDIR;
        }
        int rc = vfs_fd_path_idx(v, path, sizeof(path));
        fd_unpin(v);
        if (rc != 0)
            return linux_err(rc);
        return linux_err(vfs_cwd_set(t, path));
    }
    case 83: { /* mkdir */
        char path[128];
        int rc = linux_resolve(t, -100, a1, path);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        return linux_err(vfs_mkdir_path(t, path, (int)(a2 & 07777)));
    }
    case 84:   /* rmdir */
    case 87: { /* unlink */
        char path[128];
        int rc = linux_resolve(t, -100, a1, path);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        if (num == 87) { /* shm_unlink (M16) */
            rc = linux_shm_redirect(path);
            if (rc < 0)
                return rc;
        }
        return linux_err(vfs_unlink_path(t, path, num == 84 ? 1 : 0));
    }
    case 82: { /* rename */
        char oldp[128], newp[128];
        int rc = linux_resolve(t, -100, a1, oldp);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        rc = linux_resolve(t, -100, a2, newp);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        return linux_err(vfs_rename_path(t, oldp, newp));
    }
    case 76: { /* truncate */
        if ((int64_t)a2 < 0)
            return -L_EINVAL;
        char path[128];
        int rc = linux_resolve(t, -100, a1, path);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        return linux_err(vfs_truncate_path(t, path, a2));
    }
    case 77: { /* ftruncate */
        if ((int64_t)a2 < 0)
            return -L_EINVAL;
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return fd; /* EBADF; EINVAL is for dir/read-only fd */
        wl_memfd_t *mfd = wl_memfd_of(t, fd);
        if (mfd)
            return wl_memfd_ftruncate(t, mfd, a2);
        int idx = fd_pin(t, fd, NULL);
        if (idx == FD_CLOSED)
            return -L_EBADF;
        if (idx < 0) {
            fd_unpin(idx);
            return -L_EINVAL;
        }
        int64_t rc = vfs_ftruncate_idx(idx, a2);
        fd_unpin(idx);
        return linux_err(rc);
    }
    case 74: /* fsync */
    case 75: { /* fdatasync (same flush: no separate metadata) */
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return fd;
        int idx = fd_pin(t, fd, NULL);
        if (idx == FD_CLOSED)
            return -L_EBADF;
        if (FD_IS_PIPE(idx) || FD_IS_IPC(idx)) {
            fd_unpin(idx);
            return -L_EINVAL;
        }
        if (FD_IS_CONSOLE(idx)) {
            fd_unpin(idx);
            return 0;
        }
        int64_t rc = vfs_fsync_idx(idx);
        fd_unpin(idx);
        return linux_err(rc);
    }
    case 95: { /* umask: shared by all threads (review M2) */
        int old = t->umask;
        uint64_t fl = hal_read_rflags();
        hal_cli();
        for (int i = 0; i < TASK_MAX; i++) {
            task_t *o = task_by_index(i);
            if (o && (o == t ||
                      (o->is_user && o->tgid == t->tgid &&
                       o->proc == t->proc)))
                o->umask = (int)(a1 & 0777);
        }
        if (fl & (1ULL << 9))
            hal_sti();
        return old;
    }
    case 89:   /* readlink */
    case 267: { /* readlinkat (M14: real symlinks) */
        char path[128];
        int rc = linux_resolve(t, num == 89 ? -100 : (int64_t)a1,
                               num == 89 ? a1 : a2, path);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        uint64_t user_buf = num == 89 ? a2 : a3;
        uint64_t cap = num == 89 ? a3 : a4;
        if (cap > 4096)
            cap = 4096;
        char target[128];
        int64_t n = vfs_readlink_path(t, path, target,
                                      sizeof(target));
        if (n < 0)
            return linux_err(n);
        uint64_t m = (uint64_t)n < cap ? (uint64_t)n : cap;
        if (m && copy_to_user(user_buf, target, m) != 0)
            return -L_EFAULT;
        return (int64_t)m;
    }
    case 88:   /* symlink */
    case 266: { /* symlinkat (M14) */
        char target[128], path[128];
        int rc = linux_copy_path(target, a1);
        if (rc == -2)
            return -L_ENOENT; /* empty target */
        if (rc != 0)
            return rc;
        rc = linux_resolve(t, num == 88 ? -100 : (int64_t)a2,
                           num == 88 ? a2 : a3, path);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        return linux_err(vfs_symlink_path(t, target, path));
    }
    case 86:  /* link */
    case 265: /* linkat: no hard links in TushiFS, EPERM honest */
        return -L_EPERM;
    case 90: { /* chmod */
        char path[128];
        int rc = linux_resolve(t, -100, a1, path);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        return linux_err(vfs_chmod_path(t, path, (uint32_t)a2));
    }
    case 91: { /* fchmod */
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return fd;
        int idx = fd_pin(t, fd, NULL);
        if (idx == FD_CLOSED || idx < 0) {
            if (idx != FD_CLOSED)
                fd_unpin(idx);
            return -L_EBADF;
        }
        char path[128];
        int rc = vfs_fd_path_any_idx(idx, path, sizeof(path));
        fd_unpin(idx);
        if (rc != 0)
            return linux_err(rc);
        return linux_err(vfs_chmod_path(t, path, (uint32_t)a2));
    }
    case 92:   /* chown (follows) */
    case 94: { /* lchown (the link itself, M14) */
        char path[128];
        int rc = linux_resolve(t, -100, a1, path);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        if (((int64_t)a2 < -1 || (int64_t)a2 > TUSHI_ID_MAX) ||
            ((int64_t)a3 < -1 || (int64_t)a3 > TUSHI_ID_MAX))
            return -L_EINVAL;
        return linux_err(vfs_chown_path(t, path, (int)(int64_t)a2,
                                        (int)(int64_t)a3,
                                        num == 92));
    }
    case 102: case 107: /* getuid/geteuid */
        return t->uid;
    case 104: case 108: /* getgid/getegid */
        return t->gid;
    case 105: { /* setuid: root only, drop is irreversible */
        if (t->uid != 0)
            return -L_EPERM;
        if (a1 > TUSHI_ID_MAX)
            return -L_EINVAL;
        t->uid = (int)a1;
        if (t->uid != 0)
            t->caps = 0;
        return 0;
    }
    case 106: /* setgid: root only */
        if (t->uid != 0)
            return -L_EPERM;
        if (a1 > TUSHI_ID_MAX)
            return -L_EINVAL;
        t->gid = (int)a1;
        return 0;
    case 110: /* getppid */
        return t->parent_pid;
    case 109: { /* setpgid (M16) */
        int64_t pid = (int64_t)a1, pgid = (int64_t)a2;
        if (pid < 0 || pid > 0x7fffffffLL || pgid < 0 ||
            pgid > 0x7fffffffLL)
            return -L_EINVAL;
        task_t *dst = pid == 0 ? task_by_pid(t->tgid)
                               : task_by_pid((int)pid);
        if (!dst || !dst->is_user || dst->is_thread ||
            dst->state == TASK_ZOMBIE ||
            dst->state == TASK_REAPING)
            return -L_ESRCH;
        if (dst->tgid != t->tgid && dst->parent_pid != t->tgid)
            return -L_ESRCH; /* self or own child only */
        if (dst->sid != t->sid)
            return -L_EPERM; /* different session */
        if (dst->pgid == dst->id && dst->sid == dst->id)
            return -L_EPERM; /* session leader */
        if (dst->tgid != t->tgid && dst->did_exec)
            return -L_EACCES; /* child already exec'd */
        int new_pgid = pgid == 0 ? dst->id : (int)pgid;
        if (new_pgid != dst->id) {
            /* Target group must exist in the same session. */
            int exists = 0;
            for (int i = 0; i < TASK_MAX; i++) {
                task_t *o = task_by_index(i);
                if (o && o->is_user && o->pgid == new_pgid &&
                    o->sid == dst->sid &&
                    o->state != TASK_ZOMBIE &&
                    o->state != TASK_REAPING)
                    exists = 1;
            }
            if (!exists)
                return -L_EPERM;
        }
        for (int i = 0; i < TASK_MAX; i++) {
            task_t *o = task_by_index(i);
            if (o && o->is_user && o->tgid == dst->tgid &&
                o->proc == dst->proc)
                o->pgid = new_pgid;
        }
        return 0;
    }
    case 111: /* getpgrp */
        return t->pgid;
    case 112: { /* setsid (M16): new session+group, detach tty */
        if (t->pgid == t->tgid)
            return -L_EPERM; /* process group leader */
        for (int i = 0; i < TASK_MAX; i++) {
            task_t *o = task_by_index(i);
            if (o && o->is_user && o->tgid == t->tgid &&
                o->proc == t->proc) {
                o->pgid = t->tgid;
                o->sid = t->tgid;
            }
        }
        if (tty_fg_pgrp() == t->tgid)
            tty_set_fg_pgrp(0);
        return t->tgid;
    }
    case 121: { /* getpgid */
        int64_t pid = (int64_t)a1;
        if (pid < 0 || pid > 0x7fffffffLL)
            return -L_ESRCH;
        task_t *dst = pid == 0 ? t : task_by_pid((int)pid);
        if (!dst || !dst->is_user ||
            dst->state == TASK_ZOMBIE ||
            dst->state == TASK_REAPING)
            return -L_ESRCH;
        return dst->pgid;
    }
    case 124: { /* getsid */
        int64_t pid = (int64_t)a1;
        if (pid < 0 || pid > 0x7fffffffLL)
            return -L_ESRCH;
        task_t *dst = pid == 0 ? t : task_by_pid((int)pid);
        if (!dst || !dst->is_user ||
            dst->state == TASK_ZOMBIE ||
            dst->state == TASK_REAPING)
            return -L_ESRCH;
        return dst->sid;
    }
    case 127: { /* rt_sigpending */
        if (a2 != 8)
            return -L_EINVAL;
        uint64_t pending = t->pending_signals & t->blocked_signals;
        if (copy_to_user(a1, &pending, 8) != 0)
            return -L_EFAULT;
        return 0;
    }
    case 130: { /* rt_sigsuspend */
        if (a2 != 8)
            return -L_EINVAL;
        uint64_t mask;
        if (copy_from_user(&mask, a1, 8) != 0)
            return -L_EFAULT;
        uint64_t old = t->blocked_signals;
        t->blocked_signals = mask & ~((1ULL << 8) | (1ULL << 18));
        while (!signal_deliverable(t))
            task_sleep(1);
        t->blocked_signals = old;
        return -L_EINTR;
    }
    case 158: { /* arch_prctl */
        if (a1 == 0x1002) { /* ARCH_SET_FS */
            if (a2 >= TUSHI_USER_LIMIT)
                return -L_EINVAL;
            t->fs_base = a2;
            hal_wrmsr(MSR_FS_BASE, a2);
            return 0;
        }
        if (a1 == 0x1003) { /* ARCH_GET_FS */
            uint64_t v = t->fs_base;
            if (copy_to_user(a2, &v, 8) != 0)
                return -L_EFAULT;
            return 0;
        }
        if (a1 == 0x1001) { /* ARCH_SET_GS */
            if (a2 >= TUSHI_USER_LIMIT)
                return -L_EINVAL;
            t->gs_base = a2;
            hal_wrmsr(0xC0000101u, a2);
            return 0;
        }
        if (a1 == 0x1004) { /* ARCH_GET_GS */
            uint64_t v = t->gs_base;
            if (copy_to_user(a2, &v, 8) != 0)
                return -L_EFAULT;
            return 0;
        }
        return -L_EINVAL;
    }
    case 186: /* gettid */
        return t->id;
    case 200: { /* tkill */
        if (a1 > 0x7fffffffULL || a2 > 31)
            return a2 > 31 ? -L_EINVAL : -L_ESRCH;
        task_t *dst = task_by_pid((int)a1);
        if (!dst || dst->state == TASK_ZOMBIE)
            return -L_ESRCH;
        if (!linux_kill_perm(t, dst))
            return -L_EPERM;
        return linux_err(signal_send(dst, (int)a2));
    }
    case 202: { /* futex (M16: process-shared when
                   FUTEX_PRIVATE_FLAG is absent) */
        int op = (int)(a2 & 0x7f);
        int shared = !(a2 & 128);
        if (op == 0 || op == 9) { /* WAIT / WAIT_BITSET */
            uint64_t timeout = UINT64_MAX;
            if (a4) {
                uint64_t ts[2];
                if (copy_from_user(ts, a4, 16) != 0)
                    return -L_EFAULT;
                if (ts[1] >= 1000000000ULL)
                    return -L_EINVAL;
                if (op == 9) {
                    /* WAIT_BITSET timeout is an ABSOLUTE
                     * deadline (glibc cond_timedwait /
                     * sem_timedwait): CLOCK_REALTIME when
                     * FUTEX_CLOCK_REALTIME (0x100) is set,
                     * else CLOCK_MONOTONIC. Treating it as
                     * relative (the old code) made realtime
                     * deadlines sleep ~forever: found by
                     * glibc-pthread2 cond_timedwait. The
                     * bitset mask itself is not modelled
                     * (wakes wake any waiter, declared). */
                    uint64_t now[2];
                    if (a2 & 0x100) {
                        linux_realtime_ts(now);
                    } else {
                        uint64_t ticks = pit_ticks();
                        now[0] = ticks / 100;
                        now[1] = (ticks % 100) * 10000000ULL;
                    }
                    if (ts[0] < now[0] ||
                        (ts[0] == now[0] && ts[1] <= now[1]))
                        timeout = 0;
                    else {
                        uint64_t dsec = ts[0] - now[0];
                        int64_t dnsec = (int64_t)ts[1] -
                                        (int64_t)now[1];
                        if (dnsec < 0) {
                            dsec--;
                            dnsec += 1000000000LL;
                        }
                        timeout = dsec > (1ULL << 40) / 100
                                      ? (1ULL << 40)
                                      : dsec * 100 +
                                            (uint64_t)dnsec /
                                                10000000ULL +
                                            1;
                    }
                } else {
                    /* WAIT timeout is relative. */
                    timeout = ts[0] > (1ULL << 40) / 100
                                  ? (1ULL << 40)
                                  : ts[0] * 100 +
                                        ts[1] / 10000000ULL;
                }
            }
            int64_t rc = futex_wait(a1, (uint32_t)a3, timeout,
                                    shared);
            if (rc == 1)
                return -L_ETIMEDOUT;
            return linux_err(rc);
        }
        if (op == 1 || op == 10) /* WAKE / WAKE_BITSET */
            return linux_err(futex_wake(a1, (int)a3, shared));
        return -L_ENOSYS;
    }
    case 217: { /* getdents64 */
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return fd;
        int gflags = 0;
        int idx = fd_pin(t, fd, &gflags);
        if (idx == FD_CLOSED)
            return -L_EBADF;
        if (idx < 0 || (gflags & FD_FLAG_PATH)) {
            fd_unpin(idx);
            return (gflags & FD_FLAG_PATH) ? -L_EBADF
                                           : -L_ENOTDIR;
        }
        int64_t rc = vfs_getdents64_idx(idx, a2, a3);
        fd_unpin(idx);
        return linux_err(rc);
    }
    case 218: /* set_tid_address */
        t->clear_tid_addr = a1;
        return t->id;
    case 228: { /* clock_gettime */
        uint64_t ts[2];
        if (a1 == 0 || a1 == 5) { /* REALTIME[_COARSE]: anchored
                                     RTC+PIT, monotonic, 10 ms
                                     grain; coarse truncates to
                                     whole seconds, declared */
            linux_realtime_ts(ts);
            if (a1 == 5)
                ts[1] = 0;
        } else if (a1 == 1 || a1 == 4 || a1 == 6 || a1 == 7) {
            /* MONOTONIC/RAW/COARSE/BOOTTIME: one PIT tick clock;
             * no suspend exists, so BOOTTIME == MONOTONIC and
             * COARSE has the same honest 10 ms grain. */
            uint64_t ticks = pit_ticks();
            ts[0] = ticks / 100;
            ts[1] = (ticks % 100) * 10000000ULL;
        } else if (a1 == 2 || a1 == 3) {
            /* PROCESS/THREAD CPU time from PIT accounting:
             * thread = own ticks, process = sum over threads. */
            uint64_t ticks = t->cpu_ticks;
            if (a1 == 2) {
                ticks = 0;
                for (int i = 0; i < TASK_MAX; i++) {
                    task_t *o = task_by_index(i);
                    if (o && o->proc == t->proc)
                        ticks += o->cpu_ticks;
                }
            }
            ts[0] = ticks / 100;
            ts[1] = (ticks % 100) * 10000000ULL;
        } else {
            return -L_EINVAL;
        }
        if (copy_to_user(a2, ts, 16) != 0)
            return -L_EFAULT;
        return 0;
    }
    case 229: { /* clock_getres: honest resolutions */
        if (a1 > 7)
            return -L_EINVAL;
        if (a2) {
            /* Anchored realtime and the tick/CPU clocks are
             * all 10 ms PIT grain; REALTIME_COARSE truncates
             * to whole seconds in clock_gettime. */
            uint64_t ts[2] = {a1 == 5 ? 1ULL : 0,
                              a1 == 5 ? 0 : 10000000ULL};
            if (copy_to_user(a2, ts, 16) != 0)
                return -L_EFAULT;
        }
        return 0;
    }
    case 96: { /* gettimeofday */
        if (a1) {
            uint64_t ts[2];
            linux_realtime_ts(ts);
            uint64_t tv[2] = {ts[0], ts[1] / 1000};
            if (copy_to_user(a1, tv, 16) != 0)
                return -L_EFAULT;
        }
        if (a2) { /* obsolete tz: UTC, declared */
            int32_t tz[2] = {0, 0};
            if (copy_to_user(a2, tz, 8) != 0)
                return -L_EFAULT;
        }
        return 0;
    }
    case 231: { /* exit_group: every thread of the process */
        task_group_exit(t, (int)a1);
        process_close_fds_on_exit(t);
        task_exit((int)a1);
    }
    case 234: { /* tgkill */
        if (a1 > 0x7fffffffULL || a2 > 0x7fffffffULL || a3 > 31)
            return a3 > 31 ? -L_EINVAL : -L_ESRCH;
        task_t *dst = task_by_pid((int)a2);
        if (!dst || dst->tgid != (int)a1 ||
            dst->state == TASK_ZOMBIE)
            return -L_ESRCH;
        if (!linux_kill_perm(t, dst))
            return -L_EPERM;
        return linux_err(signal_send(dst, (int)a3));
    }
    case 257: /* openat (M12: real dirfd) */
        return linux_open_at(t, (int64_t)a1, a2, a3, a4);
    case 258: { /* mkdirat */
        char path[128];
        int rc = linux_resolve(t, (int64_t)a1, a2, path);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        return linux_err(vfs_mkdir_path(t, path, (int)(a3 & 07777)));
    }
    case 262: { /* newfstatat */
        if (a4 & ~(uint64_t)(0x100 /* AT_SYMLINK_NOFOLLOW (M14) */ |
                             0x1000 /* AT_EMPTY_PATH */))
            return -L_EINVAL;
        char path[128];
        int rc = linux_resolve(t, (int64_t)a1, a2, path);
        if (rc == -2) {
            if ((a4 & 0x1000) && (int64_t)a1 >= 0)
                return linux_stat_common(0, a3, 1, a1, 1);
            return -L_ENOENT;
        }
        if (rc != 0)
            return rc;
        tushi_stat_t st;
        rc = (a4 & 0x100) ? vfs_lstat_path(t, path, &st)
                          : vfs_stat_path(t, path, &st);
        if (rc != 0)
            return linux_err(rc);
        return linux_stat_fill(&st, linux_mode_of(&st), a3);
    }
    case 263: { /* unlinkat */
        if (a3 & ~(uint64_t)0x200 /* AT_REMOVEDIR */)
            return -L_EINVAL;
        char path[128];
        int rc = linux_resolve(t, (int64_t)a1, a2, path);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        rc = linux_shm_redirect(path); /* shm_unlink (M16) */
        if (rc < 0)
            return rc;
        return linux_err(vfs_unlink_path(t, path,
                                         (a3 & 0x200) ? 1 : 0));
    }
    case 264:   /* renameat */
    case 316: { /* renameat2 */
        if (num == 316 && a5 != 0)
            return -L_EINVAL; /* RENAME_* flags unsupported */
        char oldp[128], newp[128];
        int rc = linux_resolve(t, (int64_t)a1, a2, oldp);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        rc = linux_resolve(t, (int64_t)a3, a4, newp);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        return linux_err(vfs_rename_path(t, oldp, newp));
    }
    case 268: { /* fchmodat */
        if (a4 & 0x100) /* AT_SYMLINK_NOFOLLOW: not supported,
                           like most Linux filesystems */
            return -L_EOPNOTSUPP;
        if (a4 & ~(uint64_t)0x100)
            return -L_EINVAL;
        char path[128];
        int rc = linux_resolve(t, (int64_t)a1, a2, path);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        return linux_err(vfs_chmod_path(t, path, (uint32_t)a3));
    }
    case 260: { /* fchownat */
        char path[128];
        int rc = linux_resolve(t, (int64_t)a1, a2, path);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        if (((int64_t)a3 < -1 || (int64_t)a3 > TUSHI_ID_MAX) ||
            ((int64_t)a4 < -1 || (int64_t)a4 > TUSHI_ID_MAX))
            return -L_EINVAL;
        if (a5 & ~(uint64_t)0x100)
            return -L_EINVAL;
        return linux_err(vfs_chown_path(t, path, (int)(int64_t)a3,
                                        (int)(int64_t)a4,
                                        !(a5 & 0x100)));
    }
    case 269:   /* faccessat */
    case 439: { /* faccessat2 */
        uint64_t flags = num == 439 ? a4 : 0;
        if (flags & ~(uint64_t)(0x100 | 0x200 /* AT_EACCESS: euid
                                                 == uid here */))
            return -L_EINVAL;
        char path[128];
        int rc = linux_resolve(t, (int64_t)a1, a2, path);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        uint32_t need = ((a3 & 4) ? 4u : 0u) |
                        ((a3 & 2) ? 2u : 0u) |
                        ((a3 & 1) ? 1u : 0u);
        return linux_err(vfs_access_path(
            t, path, need, !(flags & 0x100)));
    }
    case 332: { /* statx */
        if (a3 & ~(uint64_t)(0x100 | 0x1000 |
                             0x800 /* AT_STATX_SYNC_AS_STAT */ |
                             0x2000 /* AT_STATX_FORCE_SYNC: stamps
                                       are always on disk */ |
                             0x4000 /* AT_STATX_DONT_SYNC */))
            return -L_EINVAL;
        tushi_stat_t st;
        char path[128];
        int rc = linux_resolve(t, (int64_t)a1, a2, path);
        if (rc == -2) {
            /* AT_EMPTY_PATH: the fd itself is the target, so an
             * invalid/hostile fd is EBADF, not ENOENT. */
            int sfd = (a3 & 0x1000) ? linux_fd_arg(t, a1) : -1;
            if ((a3 & 0x1000) && sfd < 0)
                return sfd;
            int sidx = sfd >= 0 ? fd_pin(t, sfd, NULL) : FD_CLOSED;
            if (sidx >= 0) {
                rc = vfs_fstat_idx(sidx, &st);
                fd_unpin(sidx);
                if (rc != 0)
                    return linux_err(rc);
                return linux_statx_fill(&st, linux_mode_of(&st),
                                        a5);
            }
            if (sidx != FD_CLOSED)
                fd_unpin(sidx);
            return -L_ENOENT;
        }
        if (rc != 0)
            return rc;
        rc = (a3 & 0x100) ? vfs_lstat_path(t, path, &st)
                          : vfs_stat_path(t, path, &st);
        if (rc != 0)
            return linux_err(rc);
        return linux_statx_fill(&st, linux_mode_of(&st), a5);
    }
    case 271: { /* ppoll */
        int64_t timeout_ms = -1;
        if (a3) {
            uint64_t ts[2];
            if (copy_from_user(ts, a3, 16) != 0)
                return -L_EFAULT;
            if ((int64_t)ts[0] < 0 || ts[1] >= 1000000000ULL)
                return -L_EINVAL;
            timeout_ms = ts[0] > 1000000
                             ? 1000000000LL
                             : (int64_t)(ts[0] * 1000 +
                                         ts[1] / 1000000ULL);
        }
        return linux_poll(t, a1, a2, timeout_ms, a4);
    }
    case 273: { /* set_robust_list: stored, never walked */
        if (a2 != 24) /* sizeof(struct robust_list_head) */
            return -L_EINVAL;
        t->robust_list = a1;
        t->robust_list_len = a2;
        return 0;
    }
    case 274: { /* get_robust_list: own or another task's
                   (review LOW). Same-uid (or root) reads the
                   real stored head/len; a different uid is
                   EPERM, a missing task ESRCH, like Linux. */
        task_t *dst = t;
        if (a1 != 0) {
            if (a1 > 0x7fffffffULL)
                return -L_ESRCH;
            dst = task_by_pid((int)a1);
            if (!dst || dst->state == TASK_ZOMBIE ||
                dst->state == TASK_REAPING)
                return -L_ESRCH;
            if (t->uid != 0 && dst->uid != t->uid)
                return -L_EPERM;
        }
        uint64_t head = dst->robust_list;
        uint64_t len = dst->robust_list_len;
        if (copy_to_user(a2, &head, 8) != 0 ||
            copy_to_user(a3, &len, 8) != 0)
            return -L_EFAULT;
        return 0;
    }
    case 97:   /* getrlimit */
    case 160:  /* setrlimit */
    case 302: { /* prlimit64 (M13: set is real, see process.h) */
        uint64_t resource, new_ptr, old_ptr;
        if (num == 302) {
            if (a1 != 0 && (int64_t)a1 != t->id &&
                (int64_t)a1 != t->tgid)
                return -L_ESRCH; /* other processes: declared */
            resource = a2;
            new_ptr = a3;
            old_ptr = a4;
        } else {
            resource = a1;
            new_ptr = num == 160 ? a2 : 0;
            old_ptr = num == 97 ? a2 : 0;
        }
        if (resource > 15)
            return -L_EINVAL;
        process_t *p = t->proc;
        if (old_ptr) {
            uint64_t out[2] = {p->rlim[resource][0],
                               p->rlim[resource][1]};
            if (copy_to_user(old_ptr, out, sizeof(out)) != 0)
                return -L_EFAULT;
        }
        if (new_ptr) {
            uint64_t in[2];
            if (copy_from_user(in, new_ptr, sizeof(in)) != 0)
                return -L_EFAULT;
            if (in[0] > in[1])
                return -L_EINVAL; /* soft above hard */
            if (in[1] > p->rlim[resource][1] && t->uid != 0)
                return -L_EPERM; /* raising hard needs root */
            if (resource == 7 && in[1] > TASK_FD_MAX)
                return -L_EINVAL; /* fd table size is the cap */
            p->rlim[resource][0] = in[0];
            p->rlim[resource][1] = in[1];
        }
        return 0;
    }
    case 203: { /* sched_setaffinity: tasks run on the BSP
                   (SMP scheduler partial, declared); a mask
                   without CPU 0 cannot be honoured */
        if (a1 != 0 && (int64_t)a1 != t->id &&
            (int64_t)a1 != t->tgid)
            return -L_ESRCH;
        if (a2 < 8)
            return -L_EINVAL; /* smaller than one CPU word */
        uint64_t mask = 0;
        if (copy_from_user(&mask, a3, 8) != 0)
            return -L_EFAULT;
        if (mask != 1)
            return -L_EINVAL; /* only CPU 0 exists for tasks;
                                 any other bit (incl. CPU0+CPU1)
                                 cannot be honoured, declared */
        /* Bytes beyond the first word must be zero too: a mask
         * naming CPU >= 64 is not silently truncated. Scan is
         * capped at 128 bytes (1024 CPUs); a larger size with
         * junk beyond that is the caller's declared limit. */
        uint64_t scan = a2 > 128 ? 128 : a2;
        for (uint64_t i = 8; i < scan; i++) {
            uint8_t byte = 0;
            if (copy_from_user(&byte, a3 + i, 1) != 0)
                return -L_EFAULT;
            if (byte != 0)
                return -L_EINVAL;
        }
        return 0;
    }
    case 204: { /* sched_getaffinity: CPU 0 only, honest */
        if (a1 != 0 && (int64_t)a1 != t->id &&
            (int64_t)a1 != t->tgid)
            return -L_ESRCH;
        if (a2 < 8)
            return -L_EINVAL;
        uint64_t mask = 1;
        if (copy_to_user(a3, &mask, 8) != 0)
            return -L_EFAULT;
        /* Zero the rest of the caller's mask (capped 128 B) so
         * CPU_COUNT over a full cpu_set_t is exact. */
        uint64_t zero = 0;
        uint64_t scan = a2 > 128 ? 128 : a2;
        for (uint64_t i = 8; i + 8 <= scan; i += 8)
            if (copy_to_user(a3 + i, &zero, 8) != 0)
                return -L_EFAULT;
        return 8;
    }
    case 309: { /* getcpu: BSP, node 0 (declared) */
        if (a3)
            return -L_EINVAL; /* tcache must be NULL (Linux) */
        uint32_t zero = 0;
        if (a1 && copy_to_user(a1, &zero, 4) != 0)
            return -L_EFAULT;
        if (a2 && copy_to_user(a2, &zero, 4) != 0)
            return -L_EFAULT;
        return 0;
    }
    case 324: { /* membarrier: QUERY reports no expedited
                   commands supported (honest); anything else
                   EINVAL like Linux for unsupported cmds.
                   musl does not require it; glibc falls back. */
        if (a1 == 0 && a2 == 0)
            return 0;
        return -L_EINVAL;
    }
    case 334: /* rseq: not implemented, honest ENOSYS.
                 musl does not use it; glibc falls back. */
    case 435: /* clone3: not implemented, honest ENOSYS;
                 callers fall back to clone. */
        return -L_ENOSYS;
    case 25: /* mremap */
        return linux_err(process_mremap(a1, a2, a3, a4));
    case 28: /* madvise */
        return linux_err(process_madvise(a1, a2, a3));
    case 27: /* mincore (SWARM track C: grep-sys residency
                probe; real present-bit walk in process.c) */
        return linux_err(process_mincore(a1, a2, a3));
    case 326: { /* copy_file_range (SWARM track C): real copy
                   between regular files via pread/pwrite on
                   pinned fds. flags must be 0 (EINVAL else,
                   like Linux). NULL offsets use and advance
                   the fd offsets; explicit offsets leave them
                   untouched and are updated in place. Short
                   counts are returned (cap 1 MiB per call,
                   declared; Linux also returns short). Same
                   inode overlapping ranges = EINVAL. Append
                   out-fd with explicit offset = EBADF. */
        if (a6 != 0)
            return -L_EINVAL;
        int fd_in = linux_fd_arg(t, a1);
        int fd_out = linux_fd_arg(t, a3);
        if (fd_in < 0 || fd_out < 0)
            return -L_EBADF;
        int idx_in = fd_pin(t, fd_in, NULL);
        if (idx_in == FD_CLOSED)
            return -L_EBADF;
        if (idx_in < 0) { /* console/pipe: not a regular file */
            fd_unpin(idx_in);
            return -L_EINVAL;
        }
        int idx_out = fd_pin(t, fd_out, NULL);
        if (idx_out == FD_CLOSED) {
            fd_unpin(idx_in);
            return -L_EBADF;
        }
        if (idx_out < 0) {
            fd_unpin(idx_out);
            fd_unpin(idx_in);
            return -L_EINVAL;
        }
        int64_t rc = -L_EINVAL;
        tushi_stat_t st_in, st_out;
        int info_in = vfs_fd_info_idx(idx_in);
        int info_out = vfs_fd_info_idx(idx_out);
        if (info_in < 0 || info_out < 0 ||
            !(info_in & 1) || !(info_out & 2))
            rc = -L_EBADF; /* not open for read/write resp. */
        else if (vfs_fstat_idx(idx_in, &st_in) != 0 ||
                 vfs_fstat_idx(idx_out, &st_out) != 0)
            rc = -L_EBADF;
        else if (st_in.is_dir || st_out.is_dir)
            rc = -L_EISDIR;
        else if ((info_in & 32) || (info_out & 32) ||
                 st_in.type != TUSHI_TYPE_REG ||
                 st_out.type != TUSHI_TYPE_REG)
            rc = -L_EINVAL; /* regular files only: /dev/zero,
                               /proc snapshots etc. are not
                               copy_file_range sources (Linux
                               EINVAL; audit swarm2 G) */
        else if ((info_out & 8) && a4 != 0)
            rc = -L_EBADF; /* O_APPEND + explicit offset */
        else {
            int64_t off_in, off_out;
            int bad = 0;
            if (a2) {
                if (copy_from_user(&off_in, a2, 8) != 0)
                    bad = 1;
            } else
                off_in = vfs_seek_idx(idx_in, 0, TUSHI_SEEK_CUR);
            if (!bad && a4) {
                if (copy_from_user(&off_out, a4, 8) != 0)
                    bad = 1;
            } else if (!bad)
                off_out = (info_out & 8)
                              ? (int64_t)st_out.size
                              : vfs_seek_idx(idx_out, 0,
                                             TUSHI_SEEK_CUR);
            if (bad)
                rc = -L_EFAULT;
            else if (off_in < 0 || off_out < 0)
                rc = -L_EINVAL;
            else if (off_in > (int64_t)1 << 30 ||
                     off_out > (int64_t)1 << 30)
                rc = -27; /* EFBIG: beyond any TushiFS file
                             (also keeps off+done overflow-free) */
            else if (st_in.inode == st_out.inode && a5 != 0 &&
                     (unsigned __int128)(uint64_t)off_in <
                         (unsigned __int128)(uint64_t)off_out + a5 &&
                     (unsigned __int128)(uint64_t)off_out <
                         (unsigned __int128)(uint64_t)off_in + a5)
                rc = -L_EINVAL; /* overlapping same-file copy */
            else {
                uint64_t want = a5;
                if (want > 1024ULL * 1024)
                    want = 1024ULL * 1024;
                uint8_t buf[4096];
                uint64_t done = 0;
                rc = 0;
                while (done < want) {
                    uint64_t chunk = want - done;
                    if (chunk > sizeof(buf))
                        chunk = sizeof(buf);
                    int64_t got = vfs_pread_idx(
                        idx_in, buf, chunk,
                        (uint64_t)off_in + done);
                    if (got < 0) {
                        rc = done ? (int64_t)done
                                  : linux_err(got);
                        break;
                    }
                    if (got == 0)
                        break; /* EOF */
                    int64_t put = vfs_pwrite_idx(
                        idx_out, buf, (uint64_t)got,
                        (uint64_t)off_out + done);
                    if (put < 0) {
                        rc = done ? (int64_t)done
                                  : linux_err(put);
                        break;
                    }
                    done += (uint64_t)put;
                    if (put < got)
                        break;
                }
                if (rc == 0)
                    rc = (int64_t)done;
                if (done > 0) {
                    if (a2) {
                        int64_t v = off_in + (int64_t)done;
                        if (copy_to_user(a2, &v, 8) != 0)
                            rc = -L_EFAULT;
                    } else
                        vfs_seek_idx(idx_in,
                                     off_in + (int64_t)done,
                                     TUSHI_SEEK_SET);
                    if (a4) {
                        int64_t v = off_out + (int64_t)done;
                        if (copy_to_user(a4, &v, 8) != 0)
                            rc = -L_EFAULT;
                    } else if (!(info_out & 8))
                        vfs_seek_idx(idx_out,
                                     off_out + (int64_t)done,
                                     TUSHI_SEEK_SET);
                }
            }
        }
        fd_unpin(idx_out);
        fd_unpin(idx_in);
        return rc;
    }
    case 40: { /* sendfile (SWARM2 track E): real copy from a
                  regular in-file to file/pipe/console/socket
                  out-fd via kernel staging. Explicit offset:
                  pread semantics, *offset updated, in-fd
                  offset untouched; NULL offset uses and
                  advances the in-fd offset. Out-fd offset
                  advances for regular files (fd_write_kernel).
                  Cap 1 MiB per call (short count, declared;
                  Linux also returns short). In-fd not a
                  regular file / out opened O_APPEND / same
                  inode overlap = EINVAL, like Linux. */
        int fd_out = linux_fd_arg(t, a1);
        int fd_in = linux_fd_arg(t, a2);
        if (fd_out < 0 || fd_in < 0)
            return -L_EBADF;
        int idx_in = fd_pin(t, fd_in, NULL);
        if (idx_in == FD_CLOSED)
            return -L_EBADF;
        if (idx_in < 0) { /* console/pipe/socket input */
            fd_unpin(idx_in);
            return -L_EINVAL;
        }
        int64_t rc = -L_EINVAL;
        tushi_stat_t st_in, st_out;
        int info_in = vfs_fd_info_idx(idx_in);
        int out_is_file = 0, idx_out = -1;
        {
            int v = fd_pin(t, fd_out, NULL);
            if (v == FD_CLOSED) {
                fd_unpin(idx_in);
                return -L_EBADF;
            }
            if (v >= 0) {
                out_is_file = 1;
                idx_out = v;
            } else
                fd_unpin(v);
        }
        if (info_in < 0 || !(info_in & 1))
            rc = -L_EBADF; /* in not open for reading */
        else if (vfs_fstat_idx(idx_in, &st_in) != 0)
            rc = -L_EBADF;
        else if (st_in.is_dir)
            rc = -L_EINVAL;
        else if (out_is_file &&
                 (vfs_fd_info_idx(idx_out) < 0 ||
                  !(vfs_fd_info_idx(idx_out) & 2)))
            rc = -L_EBADF; /* out not open for writing */
        else if (out_is_file && (vfs_fd_info_idx(idx_out) & 8))
            rc = -L_EINVAL; /* O_APPEND out, like Linux */
        else if (out_is_file &&
                 vfs_fstat_idx(idx_out, &st_out) == 0 &&
                 st_out.is_dir)
            rc = -L_EINVAL;
        else {
            int64_t off_in;
            int bad = 0;
            if (a3) {
                if (copy_from_user(&off_in, a3, 8) != 0)
                    bad = 1;
            } else
                off_in = vfs_seek_idx(idx_in, 0, TUSHI_SEEK_CUR);
            if (bad)
                rc = -L_EFAULT;
            else if (off_in < 0)
                rc = -L_EINVAL;
            else if (off_in > (int64_t)1 << 30)
                rc = -27; /* EFBIG beyond any TushiFS file */
            else if (out_is_file &&
                     vfs_fstat_idx(idx_out, &st_out) == 0 &&
                     st_in.inode == st_out.inode && a4 != 0)
                rc = -L_EINVAL; /* same-file sendfile */
            else {
                uint64_t want = a4;
                if (want > 1024ULL * 1024)
                    want = 1024ULL * 1024;
                uint8_t buf[4096];
                uint64_t done = 0;
                rc = 0;
                while (done < want) {
                    uint64_t chunk = want - done;
                    if (chunk > sizeof(buf))
                        chunk = sizeof(buf);
                    int64_t got = vfs_pread_idx(
                        idx_in, buf, chunk,
                        (uint64_t)off_in + done);
                    if (got < 0) {
                        rc = done ? (int64_t)done
                                  : linux_err(got);
                        break;
                    }
                    if (got == 0)
                        break; /* EOF */
                    int64_t put = fd_write_kernel(
                        t, fd_out, buf, (uint64_t)got);
                    if (put < 0) {
                        rc = done ? (int64_t)done
                                  : linux_err(put);
                        break;
                    }
                    done += (uint64_t)put;
                    if (put < got)
                        break;
                }
                if (rc == 0)
                    rc = (int64_t)done;
                if (done > 0) {
                    if (a3) {
                        int64_t v = off_in + (int64_t)done;
                        if (copy_to_user(a3, &v, 8) != 0)
                            rc = -L_EFAULT;
                    } else
                        vfs_seek_idx(idx_in,
                                     off_in + (int64_t)done,
                                     TUSHI_SEEK_SET);
                }
            }
        }
        if (out_is_file)
            fd_unpin(idx_out);
        fd_unpin(idx_in);
        return rc;
    }
    case 131: { /* sigaltstack (SWARM2 track E; grep-sys probed
                   it and got ENOSYS in track C): per-thread
                   alternate signal stack, real SA_ONSTACK
                   delivery in compat.c build_sigframe.
                   stack_t {void *ss_sp; int ss_flags;
                   size_t ss_size} (24 bytes). ss_flags must
                   be 0 or SS_DISABLE (SS_ONSTACK is
                   query-only, EINVAL on set, like Linux);
                   size < MINSIGSTKSZ (2048) = ENOMEM;
                   changing it while running on it = EPERM. */
        uint64_t cur_sp = t->altstack_sp;
        uint64_t cur_size = t->altstack_size;
        int on_alt = cur_sp && f->user_rsp >= cur_sp &&
                     f->user_rsp < cur_sp + cur_size;
        if (a2) {
            uint64_t old[3] = {cur_sp,
                               (uint64_t)(uint32_t)(!cur_sp ? 2
                                                    : on_alt ? 1
                                                             : 0),
                               cur_size};
            if (copy_to_user(a2, old, sizeof(old)) != 0)
                return -L_EFAULT;
        }
        if (!a1)
            return 0;
        uint64_t nw[3];
        if (copy_from_user(nw, a1, sizeof(nw)) != 0)
            return -L_EFAULT;
        uint32_t flags = (uint32_t)nw[1];
        if (flags & ~2u)
            return -L_EINVAL;
        if (on_alt)
            return -L_EPERM;
        if (flags & 2) { /* SS_DISABLE */
            t->altstack_sp = 0;
            t->altstack_size = 0;
            return 0;
        }
        if (nw[2] < 2048)
            return -L_ENOMEM;
        if (!nw[0] || nw[0] + nw[2] < nw[0] ||
            !tushi_user_range_ok(nw[0], 1) ||
            !tushi_user_range_ok(nw[0] + nw[2] - 1, 1))
            return -L_EINVAL;
        t->altstack_sp = nw[0];
        t->altstack_size = nw[2];
        return 0;
    }
    case 137: { /* statfs: path must exist (single root mount;
                   /proc//dev paths report the root geometry,
                   declared), geometry from linux_statfs_fill. */
        char path[128];
        int rc = linux_resolve(t, -100, a1, path);
        if (rc == -2)
            return -L_ENOENT;
        if (rc != 0)
            return rc;
        tushi_stat_t st;
        int src = vfs_stat_path(t, path, &st);
        if (src != 0)
            return (int)linux_err(src);
        return linux_statfs_fill(a2);
    }
    case 138: { /* fstatfs: regular file/dir fd reports the
                   root geometry; pipe/console/socket fd =
                   EINVAL (no pipefs/sockfs mount modelled,
                   declared). */
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return -L_EBADF;
        int v = fd_pin(t, fd, NULL);
        if (v == FD_CLOSED)
            return -L_EBADF;
        if (v < 0) {
            fd_unpin(v);
            return -L_EINVAL;
        }
        fd_unpin(v);
        return linux_statfs_fill(a2);
    }
    case 201: { /* time (mawk-sys probe): RTC realtime seconds,
                   stored through the pointer when non-NULL. */
        uint64_t now[2];
        linux_realtime_ts(now);
        if (a1 && copy_to_user(a1, now, 8) != 0)
            return -L_EFAULT;
        return (int64_t)now[0];
    }
    case 221: { /* fadvise64 (cat-sys/cp-sys probe): advisory
                   only, there is no page-cache model to hint
                   (declared); fd and advice are validated
                   like Linux (advice 0..5). */
        int fd = linux_fd_arg(t, a1);
        if (fd < 0)
            return -L_EBADF;
        if (a4 > 5)
            return -L_EINVAL;
        return 0;
    }
    case 98: { /* getrusage: cpu time real, rest zero declared.
                   who: 0 SELF, 1 THREAD (= self here, cpu_ticks
                   is per-thread), -1 CHILDREN (accumulated at
                   child exit); anything else EINVAL. */
        if ((int64_t)a1 != 0 && (int64_t)a1 != 1 &&
            (int64_t)a1 != -1)
            return -L_EINVAL;
        uint8_t buf[144];
        memset(buf, 0, sizeof(buf));
        uint64_t ticks = (int64_t)a1 == -1 ? t->children_cpu_ticks
                                           : t->cpu_ticks;
        uint64_t usec = ticks * 10000ULL;
        uint64_t sec = usec / 1000000ULL;
        uint64_t rem = usec % 1000000ULL;
        memcpy(buf + 0, &sec, 8);
        memcpy(buf + 8, &rem, 8);
        if (copy_to_user(a2, buf, sizeof(buf)) != 0)
            return -L_EFAULT;
        return 0;
    }
    case 100: { /* times */
        if (a1) {
            uint64_t buf[4] = {t->cpu_ticks, 0, 0, 0};
            if (copy_to_user(a1, buf, sizeof(buf)) != 0)
                return -L_EFAULT;
        }
        return (int64_t)pit_ticks();
    }
    case 115: { /* getgroups: only the primary gid exists */
        if ((int64_t)a1 < 0)
            return -L_EINVAL; /* write nothing */
        if (a1 == 0)
            return 1;
        int32_t gid = t->gid;
        if (copy_to_user(a2, &gid, 4) != 0)
            return -L_EFAULT;
        return 1;
    }
    case 116: /* setgroups: supplementary groups not modelled */
        if (t->uid != 0)
            return -L_EPERM;
        return a1 == 0 ? 0 : -L_ENOSYS;
    case 157: /* prctl */
        return linux_prctl(t, a1, a2);
    case 247: /* waitid */
        return linux_waitid(t, a1, a2, a3, a4);
    case 280: { /* utimensat (also futimens: path NULL) */
        if (a4 & ~(uint64_t)(0x100 /* AT_SYMLINK_NOFOLLOW */ |
                             0x1000 /* AT_EMPTY_PATH */))
            return -L_EINVAL;
        int am, mm;
        tushifs_time_t at, mt;
        int rc = linux_utimens_parse(a3, &am, &at, &mm, &mt);
        if (rc != 0)
            return rc;
        return linux_utimens_common(t, (int64_t)a1, a2,
                                    !(a4 & 0x100),
                                    (a4 & 0x1000) != 0,
                                    am, &at, mm, &mt);
    }
    case 261: { /* futimesat (path NULL = fd, glibc futimens) */
        int am, mm;
        tushifs_time_t at, mt;
        int rc = linux_utimes_parse(a3, &am, &at, &mm, &mt);
        if (rc != 0)
            return rc;
        return linux_utimens_common(t, (int64_t)a1, a2, 1, 0,
                                    am, &at, mm, &mt);
    }
    case 235: { /* utimes */
        int am, mm;
        tushifs_time_t at, mt;
        int rc = linux_utimes_parse(a2, &am, &at, &mm, &mt);
        if (rc != 0)
            return rc;
        return linux_utimens_common(t, -100, a1, 1, 0,
                                    am, &at, mm, &mt);
    }
    case 132: { /* utime: struct utimbuf { actime, modtime } */
        int am, mm;
        tushifs_time_t at, mt;
        if (!a2) {
            am = mm = VFS_TIME_NOW;
        } else {
            int64_t ub[2];
            if (copy_from_user(ub, a2, sizeof(ub)) != 0)
                return -L_EFAULT;
            am = mm = VFS_TIME_SET;
            at.sec = ub[0];
            at.nsec = 0;
            mt.sec = ub[1];
            mt.nsec = 0;
        }
        return linux_utimens_common(t, -100, a1, 1, 0,
                                    am, &at, mm, &mt);
    }
    case 318: /* getrandom: flags validated; the generator is
                 non-cryptographic (declared), GRND_RANDOM is
                 accepted with the same source */
        if (a3 & ~(uint64_t)7)
            return -L_EINVAL;
        return linux_getrandom(a1, a2);
    case 23: /* select */
        return linux_select(t, a1, a2, a3, a4, a5, 0, 0, 0);
    case 270: { /* pselect6: a6 = struct { sigset_t*, size_t }* */
        uint64_t mask_ptr = 0, mask_size = 8;
        if (a6) {
            uint64_t pair[2];
            if (copy_from_user(pair, a6, 16) != 0)
                return -L_EFAULT;
            mask_ptr = pair[0];
            mask_size = pair[1];
        }
        return linux_select(t, a1, a2, a3, a4, a5, 1, mask_ptr,
                            mask_size);
    }
    case 41: { /* socket */
        int fd_flags;
        int rc = linux_fd_flags_from(a2 & (04000 | 02000000),
                                     04000 | 02000000, &fd_flags);
        if (rc != 0)
            return rc;
        if (a1 > 0x7fffffffULL || a2 > 0x7fffffffULL ||
            a3 > 0x7fffffffULL)
            return -97; /* EAFNOSUPPORT */
        return ipc_socket_create(t, (int)a1,
                                 (int)(a2 & ~(uint64_t)(04000 |
                                                        02000000)),
                                 (int)a3, fd_flags);
    }
    case 53: { /* socketpair */
        int fd_flags;
        int rc = linux_fd_flags_from(a2 & (04000 | 02000000),
                                     04000 | 02000000, &fd_flags);
        if (rc != 0)
            return rc;
        if (!user_range_writable(a4, 8))
            return -L_EFAULT;
        int fds[2];
        int64_t src = ipc_socketpair(
            t, (int)a1, (int)(a2 & ~(uint64_t)(04000 | 02000000)),
            (int)a3, fd_flags, fds);
        if (src != 0)
            return src;
        int32_t out[2] = {fds[0], fds[1]};
        if (copy_to_user(a4, out, sizeof(out)) != 0) {
            fd_close(t, fds[0]);
            fd_close(t, fds[1]);
            return -L_EFAULT;
        }
        return 0;
    }
    case 49:   /* bind */
    case 42: { /* connect */
        int encoded, flags;
        int rc = linux_pin_fd(t, a1, &encoded, &flags);
        if (rc != 0)
            return rc;
        uint8_t addr[128];
        int alen = linux_copy_sockaddr_in(t, a2, a3, addr);
        /* Wayland display connect: make sure the kernel listener
         * on WL_DISPLAY_PATH exists (real bind/listen as the
         * desktop), then accept kernel-side after connect. */
        int is_display = 0;
        if (num == 42 && alen > 2 && addr[0] == 1 && addr[1] == 0) {
            const char *want = WL_DISPLAY_PATH;
            int i = 0;
            while (want[i] && 2 + i < alen &&
                   addr[2 + i] == (uint8_t)want[i])
                i++;
            is_display = !want[i] &&
                         (2 + i >= alen || addr[2 + i] == 0);
        }
        if (is_display) {
            int64_t lrc = wl_bridge_ensure_listener();
            if (lrc != 0) {
                fd_unpin(encoded);
                return lrc;
            }
        }
        int64_t src = alen < 0 ? alen
                      : num == 49
                          ? ipc_bind(t, encoded, addr,
                                     (uint32_t)alen)
                          : ipc_connect(t, encoded, flags, addr,
                                        (uint32_t)alen);
        if (src == 0 && is_display) {
            src = wl_bridge_accept(t);
            if (src != 0)
                ipc_shutdown(t, encoded, 2);
        }
        fd_unpin(encoded);
        return src;
    }
    case 50: { /* listen */
        int encoded, flags;
        int rc = linux_pin_fd(t, a1, &encoded, &flags);
        if (rc != 0)
            return rc;
        int64_t src = ipc_listen(t, encoded, (int)(int32_t)a2);
        fd_unpin(encoded);
        return src;
    }
    case 43:   /* accept */
    case 288: { /* accept4 */
        int accept_flags = 0;
        if (num == 288) {
            int rc = linux_fd_flags_from(a4, 04000 | 02000000,
                                         &accept_flags);
            if (rc != 0)
                return rc;
        }
        int encoded, flags;
        int rc = linux_pin_fd(t, a1, &encoded, &flags);
        if (rc != 0)
            return rc;
        uint8_t addr[128];
        uint32_t alen = 0;
        int64_t fd = ipc_accept(t, encoded, flags, accept_flags,
                                a2 ? addr : NULL, sizeof(addr),
                                a2 ? &alen : NULL);
        fd_unpin(encoded);
        if (fd < 0)
            return fd;
        if (a2) {
            int orc = linux_copy_sockaddr_out(a2, a3, addr, alen);
            if (orc != 0) {
                fd_close(t, (int)fd);
                return orc;
            }
        }
        return fd;
    }
    case 48: { /* shutdown */
        int encoded, flags;
        int rc = linux_pin_fd(t, a1, &encoded, &flags);
        if (rc != 0)
            return rc;
        int64_t src = ipc_shutdown(t, encoded, (int)(int32_t)a2);
        fd_unpin(encoded);
        return src;
    }
    case 44: { /* sendto */
        int encoded, flags;
        int rc = linux_pin_fd(t, a1, &encoded, &flags);
        if (rc != 0)
            return rc;
        uint8_t addr[128];
        int alen = 0;
        if (a5) {
            alen = linux_copy_sockaddr_in(t, a5, a6, addr);
            if (alen < 0) {
                fd_unpin(encoded);
                return alen;
            }
        }
        int64_t src = ipc_send(t, encoded, flags, a2, a3,
                               (int)(int32_t)a4,
                               a5 ? addr : NULL, (uint32_t)alen);
        fd_unpin(encoded);
        if (src > 0)
            wl_bridge_pump();
        return src;
    }
    case 45: { /* recvfrom */
        int encoded, flags;
        int rc = linux_pin_fd(t, a1, &encoded, &flags);
        if (rc != 0)
            return rc;
        uint8_t addr[128];
        uint32_t alen = 0;
        int64_t src = ipc_recv(t, encoded, flags, a2, a3,
                               (int)(int32_t)a4,
                               a5 ? addr : NULL, sizeof(addr),
                               a5 ? &alen : NULL);
        fd_unpin(encoded);
        if (src >= 0 && a5) {
            int orc = linux_copy_sockaddr_out(a5, a6, addr, alen);
            if (orc != 0)
                return orc;
        }
        return src;
    }
    case 46:   /* sendmsg */
    case 47: { /* recvmsg: iov only, no ancillary (declared) */
        int encoded, flags;
        int rc = linux_pin_fd(t, a1, &encoded, &flags);
        if (rc != 0)
            return rc;
        uint8_t mh[56];
        if (copy_from_user(mh, a2, sizeof(mh)) != 0) {
            fd_unpin(encoded);
            return -L_EFAULT;
        }
        uint64_t name_ptr, iov_ptr, control_ptr;
        uint32_t namelen, controllen;
        uint64_t iovlen;
        int32_t msg_flags;
        memcpy(&name_ptr, mh, 8);
        memcpy(&namelen, mh + 8, 4);
        memcpy(&iov_ptr, mh + 16, 8);
        memcpy(&iovlen, mh + 24, 8);
        memcpy(&control_ptr, mh + 32, 8);
        memcpy(&controllen, mh + 40, 4);
        memcpy(&msg_flags, mh + 48, 4);
        if (iovlen > 64 || (int64_t)iovlen < 0) {
            fd_unpin(encoded);
            return -L_EINVAL;
        }
        /* Up to 4 SCM_RIGHTS fds per sendmsg (libwayland batches
         * every queued fd into one cmsg: two create_pool calls
         * in one flush carry two memfds). */
        int32_t scm_ids[4];
        int scm_kinds[4];
        int n_scm = 0;
        /* MSG_CMSG_CLOEXEC is consumed here (ancillary fd flags),
         * never passed to the IPC stack. */
        int ipc_msg_flags = (int)(int32_t)a3 & ~0x40000000;
        int anc_cloexec = ((int)(int32_t)a3 & 0x40000000) != 0;
        if (num == 46 && controllen > 0) {
            /* SCM_RIGHTS: up to 4 fds, only on a bridged Wayland
             * connection: a memfd (translated to the native shm
             * id the desktop maps) or a pipe end (clipboard
             * receive, reference pinned until delivery).
             * Generic fd passing elsewhere stays EINVAL. */
            uint64_t cmsg[3];
            if (!control_ptr || controllen < 20 ||
                copy_from_user(cmsg, control_ptr,
                               sizeof(cmsg)) != 0) {
                fd_unpin(encoded);
                return -L_EINVAL;
            }
            int level = (int)(cmsg[1] & 0xffffffffu);
            int type = (int)(cmsg[1] >> 32);
            if (level != 1 || type != 1 || cmsg[0] < 20 ||
                cmsg[0] > controllen ||
                !wl_is_bridge_client(encoded)) {
                fd_unpin(encoded);
                return -L_EINVAL;
            }
            int want = (int)((cmsg[0] - 16) / 4);
            if (want < 1 || want > 4) {
                fd_unpin(encoded);
                return -L_EINVAL;
            }
            for (int i = 0; i < want; i++) {
                int32_t passed_fd;
                if (copy_from_user(&passed_fd,
                                   control_ptr + 16 + 4 * i,
                                   4) != 0) {
                    goto scm_fail;
                }
                wl_memfd_t *m = passed_fd >= 0
                                    ? wl_memfd_of(t, passed_fd)
                                    : NULL;
                if (m && m->shm_id != 0 && !m->granted) {
                    scm_ids[n_scm] = (int32_t)m->shm_id;
                    scm_kinds[n_scm] = WL_FD_KIND_SHM;
                } else if (passed_fd >= 0 &&
                           FD_IS_PIPE(wl_fd_encoded(t,
                                                    passed_fd))) {
                    int pin_flags = 0;
                    int pin = fd_pin(t, passed_fd, &pin_flags);
                    if (!FD_IS_PIPE(pin))
                        goto scm_fail;
                    scm_ids[n_scm] = pin; /* pipe, ref held */
                    scm_kinds[n_scm] = WL_FD_KIND_PIPE;
                } else {
                    goto scm_fail; /* only memfd/pipe pass */
                }
                n_scm++;
            }
            /* Queue before the bytes enter the stream: the
             * desktop pump can then never process create_pool
             * ahead of its fd (fd_queue is FIFO, so attaching
             * to an earlier fragment is harmless). Removed
             * again if the send itself fails. */
            for (int i = 0; i < n_scm; i++) {
                if (wl_bridge_queue_fd(encoded, scm_ids[i],
                                       scm_kinds[i]) != 0) {
                    for (int j = 0; j < i; j++)
                        wl_bridge_unqueue_fd(encoded,
                                             scm_ids[j],
                                             scm_kinds[j]);
                    for (int j = i; j < n_scm; j++)
                        if (scm_kinds[j] == WL_FD_KIND_PIPE)
                            fd_unpin(scm_ids[j]);
                    fd_unpin(encoded);
                    return -L_EINVAL;
                }
            }
            goto scm_done;
        scm_fail:
            for (int j = 0; j < n_scm; j++)
                if (scm_kinds[j] == WL_FD_KIND_PIPE)
                    fd_unpin(scm_ids[j]);
            fd_unpin(encoded);
            return -L_EINVAL;
        scm_done:;
        }
        struct { uint64_t base, len; } iov[64];
        for (uint64_t i = 0; i < iovlen; i++)
            if (copy_from_user(&iov[i], iov_ptr + i * 16, 16) != 0) {
                for (int j = 0; j < n_scm; j++)
                    wl_bridge_unqueue_fd(encoded, scm_ids[j],
                                         scm_kinds[j]);
                fd_unpin(encoded);
                return -L_EFAULT;
            }
        uint8_t addr[128];
        int alen = 0;
        if (num == 46 && name_ptr) {
            alen = linux_copy_sockaddr_in(t, name_ptr, namelen,
                                          addr);
            if (alen < 0) {
                for (int j = 0; j < n_scm; j++)
                    wl_bridge_unqueue_fd(encoded, scm_ids[j],
                                         scm_kinds[j]);
                fd_unpin(encoded);
                return alen;
            }
        }
        int64_t total = 0;
        /* Gather/scatter via one bounce when it fits: a dgram
         * sendmsg is one datagram, recvmsg never splits one. */
        uint64_t iov_total = 0;
        for (uint64_t i = 0; i < iovlen; i++) {
            iov_total += iov[i].len;
            if (iov_total > 0x100000)
                break;
        }
        if (iov_total <= 8192) {
            static uint8_t msg_bounce[8192];
            static mutex_t msg_mutex;
            mutex_lock(&msg_mutex);
            int64_t src;
            uint32_t out_alen = 0;
            if (num == 46) {
                uint64_t off = 0;
                src = 0;
                for (uint64_t i = 0; i < iovlen; i++) {
                    if (iov[i].len &&
                        copy_from_user(msg_bounce + off,
                                       iov[i].base,
                                       iov[i].len) != 0) {
                        src = -L_EFAULT;
                        break;
                    }
                    off += iov[i].len;
                }
                if (src == 0)
                    src = ipc_send_kernel(
                        t, encoded, flags, msg_bounce, iov_total,
                        ipc_msg_flags, name_ptr ? addr : NULL,
                        (uint32_t)alen);
            } else {
                src = ipc_recv_kernel(
                    t, encoded, flags, msg_bounce, iov_total,
                    ipc_msg_flags, name_ptr ? addr : NULL,
                    sizeof(addr), name_ptr ? &out_alen : NULL);
                if (src > 0) {
                    uint64_t off = 0;
                    for (uint64_t i = 0; i < iovlen &&
                                        off < (uint64_t)src;
                         i++) {
                        uint64_t n = iov[i].len;
                        if (n > (uint64_t)src - off)
                            n = (uint64_t)src - off;
                        if (n &&
                            copy_to_user(iov[i].base,
                                         msg_bounce + off,
                                         n) != 0) {
                            src = -L_EFAULT;
                            break;
                        }
                        off += n;
                    }
                }
                if (src >= 0 && name_ptr) {
                    if (copy_to_user(a2 + 8, &out_alen, 4) != 0 ||
                        (out_alen &&
                         copy_to_user(name_ptr, addr,
                                      out_alen < namelen
                                          ? out_alen
                                          : namelen) != 0))
                        src = -L_EFAULT;
                }
                if (src >= 0) {
                    uint32_t out_controllen = 0;
                    int32_t mflags = 0;
                    /* WAYLAND2: deliver queued SCM_RIGHTS fds
                     * (keymap memfd, clipboard pipe) with this
                     * recvmsg. Only the bounce path (iov_total
                     * <= 8192, which covers libwayland's 4096
                     * read buffer) carries ancillary data; a
                     * larger recvmsg leaves fds queued for the
                     * next one (declared). */
                    if (num == 47 && src > 0 && control_ptr &&
                        controllen >= 24 &&
                        user_range_writable(control_ptr,
                                            controllen)) {
                        int max_fds = (int)((controllen - 16) / 4);
                        if (max_fds > 4)
                            max_fds = 4;
                        int installed[4];
                        int n_inst = wl_bridge_take_anc(
                            t, encoded, max_fds, anc_cloexec,
                            installed);
                        if (n_inst > 0) {
                            uint64_t cmsg[4];
                            memset(cmsg, 0, sizeof(cmsg));
                            cmsg[0] = (uint64_t)(16 + 4 * n_inst);
                            cmsg[1] = 1 | (1ULL << 32);
                            memcpy((uint8_t *)cmsg + 16, installed,
                                   (uint32_t)n_inst * 4);
                            out_controllen =
                                (16 + 4 * (uint32_t)n_inst + 7) &
                                ~7u;
                            if (copy_to_user(control_ptr, cmsg,
                                             out_controllen) != 0)
                                out_controllen = 0;
                        }
                    }
                    copy_to_user(a2 + 40, &out_controllen, 4);
                    copy_to_user(a2 + 48, &mflags, 4);
                }
            }
            mutex_unlock(&msg_mutex);
            fd_unpin(encoded);
            /* Union audit G + WAYLAND2 multi-fd: src==0 also
             * unqueues every queued fd (no SCM queue leak);
             * kind-aware unqueue drops pipe pin references. */
            if (num == 46 && src <= 0)
                for (int i = 0; i < n_scm; i++)
                    wl_bridge_unqueue_fd(encoded, scm_ids[i],
                                         scm_kinds[i]);
            if (num == 46 && src > 0)
                wl_bridge_pump();
            return src;
        }
        if (num == 46) {
            for (uint64_t i = 0; i < iovlen; i++) {
                if (iov[i].len == 0)
                    continue;
                int64_t src = ipc_send(t, encoded, flags,
                                       iov[i].base, iov[i].len,
                                       (int)(int32_t)a3,
                                       name_ptr ? addr : NULL,
                                       (uint32_t)alen);
                if (src < 0) {
                    if (total == 0)
                        for (int j = 0; j < n_scm; j++)
                            wl_bridge_unqueue_fd(
                                encoded, scm_ids[j],
                                scm_kinds[j]);
                    fd_unpin(encoded);
                    return total ? total : src;
                }
                total += src;
                if ((uint64_t)src < iov[i].len)
                    break;
            }
        } else {
            uint32_t out_alen = 0;
            for (uint64_t i = 0; i < iovlen; i++) {
                if (iov[i].len == 0)
                    continue;
                int64_t src = ipc_recv(
                    t, encoded, flags, iov[i].base, iov[i].len,
                    ipc_msg_flags, name_ptr ? addr : NULL,
                    sizeof(addr), name_ptr ? &out_alen : NULL);
                if (src < 0) {
                    fd_unpin(encoded);
                    return total ? total : src;
                }
                total += src;
                if ((uint64_t)src < iov[i].len)
                    break;
            }
            if (name_ptr) {
                uint64_t len_ptr = a2 + 8;
                /* namelen is in/out inside msghdr */
                if (copy_to_user(len_ptr, &out_alen, 4) != 0 ||
                    (out_alen &&
                     copy_to_user(name_ptr, addr,
                                  out_alen < namelen ? out_alen
                                                     : namelen) != 0)) {
                    fd_unpin(encoded);
                    return -L_EFAULT;
                }
            }
            uint32_t zero = 0;
            int32_t mflags = 0;
            copy_to_user(a2 + 40, &zero, 4);   /* controllen */
            copy_to_user(a2 + 48, &mflags, 4); /* msg_flags */
        }
        fd_unpin(encoded);
        /* Union: total==0 unqueues all fds even for
         * zero-length iov (audit G leak fix). */
        if (num == 46 && total == 0)
            for (int i = 0; i < n_scm; i++)
                wl_bridge_unqueue_fd(encoded, scm_ids[i],
                                     scm_kinds[i]);
        if (num == 46 && total > 0)
            wl_bridge_pump();
        return total;
    }
    case 51:   /* getsockname */
    case 52: { /* getpeername */
        int encoded, flags;
        int rc = linux_pin_fd(t, a1, &encoded, &flags);
        if (rc != 0)
            return rc;
        uint8_t addr[128];
        uint32_t alen = 0;
        int64_t src = num == 51
                          ? ipc_getsockname(t, encoded, addr,
                                            sizeof(addr), &alen)
                          : ipc_getpeername(t, encoded, addr,
                                            sizeof(addr), &alen);
        fd_unpin(encoded);
        if (src != 0)
            return src;
        return linux_copy_sockaddr_out(a2, a3, addr, alen);
    }
    case 54: { /* setsockopt */
        int encoded, flags;
        int rc = linux_pin_fd(t, a1, &encoded, &flags);
        if (rc != 0)
            return rc;
        if (a5 > 64) {
            fd_unpin(encoded);
            return -L_EINVAL;
        }
        uint8_t optval[64];
        if (a5 && copy_from_user(optval, a4, a5) != 0) {
            fd_unpin(encoded);
            return -L_EFAULT;
        }
        int64_t src = ipc_setsockopt(t, encoded, (int)(int32_t)a2,
                                     (int)(int32_t)a3, optval,
                                     (uint32_t)a5);
        fd_unpin(encoded);
        return src;
    }
    case 55: { /* getsockopt */
        int encoded, flags;
        int rc = linux_pin_fd(t, a1, &encoded, &flags);
        if (rc != 0)
            return rc;
        uint32_t optlen;
        if (copy_from_user(&optlen, a5, 4) != 0) {
            fd_unpin(encoded);
            return -L_EFAULT;
        }
        if (optlen > 64) {
            fd_unpin(encoded);
            return -L_EINVAL;
        }
        uint8_t optval[64];
        memset(optval, 0, sizeof(optval));
        int64_t src = ipc_getsockopt(t, encoded, (int)(int32_t)a2,
                                     (int)(int32_t)a3, optval,
                                     &optlen);
        fd_unpin(encoded);
        if (src != 0)
            return src;
        if (optlen && copy_to_user(a4, optval, optlen) != 0)
            return -L_EFAULT;
        if (copy_to_user(a5, &optlen, 4) != 0)
            return -L_EFAULT;
        return 0;
    }
    case 284:   /* eventfd */
    case 290: { /* eventfd2 */
        int fd_flags = 0, semaphore = 0;
        if (num == 290) {
            if (a2 & ~((uint64_t)1 | 04000 | 02000000))
                return -L_EINVAL;
            semaphore = (a2 & 1) != 0;
            int rc = linux_fd_flags_from(a2 & (04000 | 02000000),
                                         04000 | 02000000,
                                         &fd_flags);
            if (rc != 0)
                return rc;
        }
        return ipc_eventfd_create(t, (uint32_t)a1, semaphore,
                                  fd_flags);
    }
    case 283: { /* timerfd_create */
        int fd_flags;
        int rc = linux_fd_flags_from(a2, 04000 | 02000000,
                                     &fd_flags);
        if (rc != 0)
            return rc;
        return ipc_timerfd_create(t, (int)(int32_t)a1, fd_flags);
    }
    case 286: { /* timerfd_settime */
        if (a2 & ~1ULL)
            return -L_EINVAL;
        int encoded, flags;
        int rc = linux_pin_fd(t, a1, &encoded, &flags);
        if (rc != 0)
            return rc;
        uint64_t its[4];
        if (copy_from_user(its, a3, sizeof(its)) != 0) {
            fd_unpin(encoded);
            return -L_EFAULT;
        }
        if (its[1] >= 1000000000ULL || its[3] >= 1000000000ULL ||
            (int64_t)its[0] < 0 || (int64_t)its[2] < 0 ||
            its[0] > 1000000000ULL || its[2] > 1000000000ULL) {
            fd_unpin(encoded);
            return -L_EINVAL;
        }
        uint64_t old_v = 0, old_i = 0;
        int64_t src = ipc_timerfd_settime(
            encoded, (a2 & 1) != 0,
            its[2] * 1000000000ULL + its[3],
            its[0] * 1000000000ULL + its[1],
            linux_realtime_now_ns(), &old_v, &old_i);
        fd_unpin(encoded);
        if (src != 0)
            return src;
        if (a4) {
            uint64_t old[4] = {old_i / 1000000000ULL,
                               old_i % 1000000000ULL,
                               old_v / 1000000000ULL,
                               old_v % 1000000000ULL};
            if (copy_to_user(a4, old, sizeof(old)) != 0)
                return -L_EFAULT;
        }
        return 0;
    }
    case 287: { /* timerfd_gettime */
        int encoded, flags;
        int rc = linux_pin_fd(t, a1, &encoded, &flags);
        if (rc != 0)
            return rc;
        uint64_t v = 0, iv = 0;
        int64_t src = ipc_timerfd_gettime(encoded,
                                          linux_realtime_now_ns(),
                                          &v, &iv);
        fd_unpin(encoded);
        if (src != 0)
            return src;
        uint64_t its[4] = {iv / 1000000000ULL, iv % 1000000000ULL,
                           v / 1000000000ULL, v % 1000000000ULL};
        if (copy_to_user(a2, its, sizeof(its)) != 0)
            return -L_EFAULT;
        return 0;
    }
    case 282:   /* signalfd */
    case 289: { /* signalfd4 */
        if (a3 != 8)
            return -L_EINVAL;
        uint64_t mask;
        if (copy_from_user(&mask, a2, 8) != 0)
            return -L_EFAULT;
        mask &= ~((1ULL << 8) | (1ULL << 18)); /* KILL/STOP */
        if ((int64_t)a1 == -1) {
            int fd_flags = 0;
            if (num == 289) {
                int rc = linux_fd_flags_from(a4, 04000 | 02000000,
                                             &fd_flags);
                if (rc != 0)
                    return rc;
            }
            return ipc_signalfd_create(t, mask, fd_flags);
        }
        int encoded, flags;
        int rc = linux_pin_fd(t, a1, &encoded, &flags);
        if (rc != 0)
            return rc;
        int64_t src = ipc_signalfd_setmask(encoded, mask);
        fd_unpin(encoded);
        return src == 0 ? (int64_t)a1 : src;
    }
    case 213: { /* epoll_create */
        if ((int64_t)a1 <= 0)
            return -L_EINVAL;
        return ipc_epoll_create(t, 0);
    }
    case 291: { /* epoll_create1 */
        int fd_flags;
        int rc = linux_fd_flags_from(a1, 02000000, &fd_flags);
        if (rc != 0)
            return rc;
        return ipc_epoll_create(t, fd_flags);
    }
    case 233: { /* epoll_ctl */
        int ep_encoded, ep_flags;
        int rc = linux_pin_fd(t, a1, &ep_encoded, &ep_flags);
        if (rc != 0)
            return rc;
        int target_encoded, target_flags;
        rc = linux_pin_fd(t, a3, &target_encoded, &target_flags);
        if (rc != 0) {
            fd_unpin(ep_encoded);
            return rc;
        }
        uint32_t events = 0;
        uint64_t data = 0;
        if (a2 != 2) { /* not DEL: event required */
            uint8_t ev[12];
            if (copy_from_user(ev, a4, sizeof(ev)) != 0) {
                fd_unpin(target_encoded);
                fd_unpin(ep_encoded);
                return -L_EFAULT;
            }
            memcpy(&events, ev, 4);
            memcpy(&data, ev + 4, 8);
        }
        int64_t src = ipc_epoll_ctl(t, ep_encoded, (int)(int32_t)a2,
                                    (int)a3, target_encoded,
                                    events, data);
        fd_unpin(target_encoded);
        fd_unpin(ep_encoded);
        return src;
    }
    case 232:   /* epoll_wait */
    case 281: { /* epoll_pwait */
        if ((int64_t)a3 <= 0 || a3 > 128)
            return -L_EINVAL;
        int ep_encoded, ep_flags;
        int rc = linux_pin_fd(t, a1, &ep_encoded, &ep_flags);
        if (rc != 0)
            return rc;
        if (!user_range_writable(a2, a3 * 12)) {
            fd_unpin(ep_encoded);
            return -L_EFAULT;
        }
        uint64_t old_mask = t->blocked_signals;
        if (num == 281 && a5) {
            if (a6 != 8) {
                fd_unpin(ep_encoded);
                return -L_EINVAL;
            }
            uint64_t mask;
            if (copy_from_user(&mask, a5, 8) != 0) {
                fd_unpin(ep_encoded);
                return -L_EFAULT;
            }
            t->blocked_signals = mask;
        }
        uint8_t out[128 * 12];
        int64_t src = ipc_epoll_wait(t, ep_encoded, out, (int)a3,
                                     (int64_t)(int32_t)a4);
        if (num == 281 && a5)
            t->blocked_signals = old_mask;
        fd_unpin(ep_encoded);
        if (src > 0 && copy_to_user(a2, out, (uint64_t)src * 12) != 0)
            return -L_EFAULT;
        return src;
    }
    case 441: { /* epoll_pwait2 */
        if ((int64_t)a3 <= 0 || a3 > 128)
            return -L_EINVAL;
        int64_t timeout_ms = -1;
        if (a4) {
            uint64_t ts[2];
            if (copy_from_user(ts, a4, 16) != 0)
                return -L_EFAULT;
            if ((int64_t)ts[0] < 0 || ts[1] >= 1000000000ULL)
                return -L_EINVAL;
            timeout_ms = ts[0] > 1000000
                             ? 1000000000LL
                             : (int64_t)(ts[0] * 1000 +
                                         ts[1] / 1000000ULL);
        }
        int ep_encoded, ep_flags;
        int rc = linux_pin_fd(t, a1, &ep_encoded, &ep_flags);
        if (rc != 0)
            return rc;
        if (!user_range_writable(a2, a3 * 12)) {
            fd_unpin(ep_encoded);
            return -L_EFAULT;
        }
        uint64_t old_mask = t->blocked_signals;
        if (a5) {
            if (a6 != 8) {
                fd_unpin(ep_encoded);
                return -L_EINVAL;
            }
            uint64_t mask;
            if (copy_from_user(&mask, a5, 8) != 0) {
                fd_unpin(ep_encoded);
                return -L_EFAULT;
            }
            t->blocked_signals = mask;
        }
        uint8_t out[128 * 12];
        int64_t src = ipc_epoll_wait(t, ep_encoded, out, (int)a3,
                                     timeout_ms);
        if (a5)
            t->blocked_signals = old_mask;
        fd_unpin(ep_encoded);
        if (src > 0 && copy_to_user(a2, out, (uint64_t)src * 12) != 0)
            return -L_EFAULT;
        return src;
    }
    case 319: /* memfd_create (Wayland wl_shm pool backing) */
        return wl_memfd_create(t, a1, a2);
    default: {
        /* ENOSYS discovery log (M13): which numbers real libc
         * code probes for, rate-limited so a probing loop
         * cannot flood the serial console. First 32, then one
         * in 1024. */
        static uint64_t enosys_count;
        uint64_t n = ++enosys_count;
        if (n <= 32 || (n & 1023) == 0)
            klog(LOG_WARN, "linux",
                 "ENOSYS nr=%u pid=%u comm=%s (count=%u)",
                 num, (uint64_t)t->id, t->name, n);
        return -L_ENOSYS;
    }
    }
}

/* ---- M9 network + M10 raw disk syscalls ---- */
static int64_t sys_net_info(uint64_t user_out)
{
    const net_info_t *ni = net_info();
    tushi_net_info_t out;
    memset(&out, 0, sizeof(out));
    if (ni) {
        for (int i = 0; i < 6; i++)
            out.mac[i] = ni->mac[i];
        out.link_up = (uint16_t)ni->link_up;
        out.ip = ni->ip;
        out.gateway = ni->gateway;
        out.dns = ni->dns;
        out.netmask = ni->netmask;
        out.rx_packets = ni->rx_packets;
        out.tx_packets = ni->tx_packets;
    }
    if (copy_to_user(user_out, &out, sizeof(out)) != 0)
        return -TUSHI_EFAULT;
    return 0;
}
static int64_t sys_disk_info(uint64_t idx, uint64_t user_out)
{
    cred_t c = current_cred();
    if (!cred_has_cap(&c, TUSHI_CAP_DISK))
        return -TUSHI_EPERM;
    blockdev_t *dev = vfs_disk((int)idx);
    if (!dev || idx > 1024)
        return -TUSHI_ENOENT;
    tushi_disk_info_t out;
    memset(&out, 0, sizeof(out));
    out.sectors = dev->sector_count;
    out.index = (uint32_t)idx;
    out.is_root = ((int)idx == vfs_root_disk_index());
    if (out.is_root) {
        out.esp_lba = vfs_root_esp_lba();
        out.esp_sectors = vfs_root_esp_sectors();
    }
    if (copy_to_user(user_out, &out, sizeof(out)) != 0)
        return -TUSHI_EFAULT;
    return 0;
}
/* Raw sector I/O for installer/updater: uid 0 or CAP_DISK,
 * bounded, bounce
 * through a kernel buffer so user pointers are fully validated by
 * copy_from/to_user before any device write happens. */
static int64_t sys_disk_rw(task_t *t, uint64_t idx, uint64_t lba,
                           uint64_t user_buf, uint64_t sectors,
                           int is_write)
{
    cred_t c = {t->uid, t->gid, t->caps};
    if (!cred_has_cap(&c, TUSHI_CAP_DISK))
        return -TUSHI_EPERM;
    blockdev_t *dev = vfs_disk((int)idx);
    if (!dev || idx > 1024)
        return -TUSHI_ENOENT;
    if (sectors == 0 || sectors > TUSHI_DISK_MAX_SECTORS)
        return -TUSHI_EINVAL;
    if (lba > dev->sector_count ||
        sectors > dev->sector_count - lba)
        return -TUSHI_EINVAL;
    static uint8_t bounce[TUSHI_DISK_MAX_SECTORS * 512];
    /* Serialise bounce use: installer/updater are single processes,
     * but two root tasks must not interleave. cli is too strong for
     * device polling; use the fs mutex as a general storage lock. */
    vfs_lock();
    int64_t rc = 0;
    if (is_write) {
        if (copy_from_user(bounce, user_buf, sectors * 512) != 0)
            rc = -TUSHI_EFAULT;
        else if (dev->write(dev->ctx, lba, (uint32_t)sectors, bounce) != 0)
            rc = -TUSHI_EIO;
        else if (dev->flush && dev->flush(dev->ctx) != 0)
            rc = -TUSHI_EIO;
    } else {
        if (dev->read(dev->ctx, lba, (uint32_t)sectors, bounce) != 0)
            rc = -TUSHI_EIO;
        else if (copy_to_user(user_buf, bounce, sectors * 512) != 0)
            rc = -TUSHI_EFAULT;
    }
    vfs_unlock();
    return rc;
}

/* ---------------- native dispatch ---------------- */

static int64_t native_dispatch(syscall_frame_t *f)
{
    task_t *t = task_current();
    uint64_t num = f->rax;
    uint64_t a1 = f->rdi, a2 = f->rsi, a3 = f->rdx, a4 = f->r10;
    switch (num) {
    case TUSHI_SYS_WRITE:
        return sys_write(a1, a2, a3);
    case TUSHI_SYS_EXIT:
        if (t->personality == PERSONALITY_WINDOWS) {
            /* ExitProcess terminates every thread. */
            task_group_exit(t, (int)a1);
        }
        process_close_fds_on_exit(t);
        task_exit((int)a1);
    case TUSHI_SYS_GETPID:
        return t->id;
    case TUSHI_SYS_YIELD:
        task_yield();
        return 0;
    case TUSHI_SYS_SLEEP:
        if (a1 > 100000)
            return -TUSHI_EINVAL;
        task_sleep(a1);
        return 0;
    case TUSHI_SYS_IPC_SEND:
        return sys_ipc_send(a1, a2, a3);
    case TUSHI_SYS_IPC_RECV:
        return sys_ipc_recv(a1);
    case TUSHI_SYS_OPEN:
        return vfs_open(t, a1, a2);
    case TUSHI_SYS_READ:
        return sys_read(a1, a2, a3);
    case TUSHI_SYS_CLOSE:
        return a1 > 0x7fffffffULL ? -TUSHI_EBADF
                                  : fd_close(t, (int)a1);
    case TUSHI_SYS_SEEK:
        return (a1 > 0x7fffffffULL || a3 > 2)
                   ? -TUSHI_EBADF
                   : fd_seek(t, (int)a1, (int64_t)a2, (int)a3);
    case TUSHI_SYS_STAT:
        return vfs_stat(t, a1, a2);
    case TUSHI_SYS_LISTDIR:
        return vfs_listdir(t, a1, a2, a3);
    case TUSHI_SYS_SPAWN:
        return sys_spawn(a1, a2, a3);
    case TUSHI_SYS_WAIT:
        return sys_wait(a1, a2);
    case TUSHI_SYS_MMAP:
        return process_mmap(a1, a2);
    case TUSHI_SYS_MUNMAP:
        return process_munmap(a1, a2);
    case TUSHI_SYS_TICKS:
        return (int64_t)pit_ticks();
    case TUSHI_SYS_CHMOD:
        return vfs_chmod(t, a1, a2);
    case TUSHI_SYS_MKDIR:
        return vfs_mkdir(t, a1);
    case TUSHI_SYS_UNLINK:
        return vfs_unlink(t, a1);
    case TUSHI_SYS_GETUID:
        return t->uid;
    case TUSHI_SYS_GETGID:
        return t->gid;
    case TUSHI_SYS_GETCAPS:
        return (int64_t)t->caps;
    case TUSHI_SYS_WIN_LOAD_LIBRARY:
        return win_load_library(a1, a2);
    case TUSHI_SYS_WIN_FREE_LIBRARY:
        return win_free_library(a1, a2, a3);
    case TUSHI_SYS_WIN_GET_MODULE:
        return win_get_module(a1, a2);
    case TUSHI_SYS_WIN_GET_PROC:
        return win_get_proc(a1, a2, a3);
    case TUSHI_SYS_WIN_CREATE_THREAD: {
        int tid = 0;
        int rc = process_win_thread(a1, a2, a3, &tid);
        if (rc != 0)
            return rc;
        if (a4 && copy_to_user(a4, &tid, 4) != 0)
            return -TUSHI_EFAULT;
        return tid;
    }
    case TUSHI_SYS_WIN_WAIT_THREAD: {
        /* a1=tid, a2=timeout ticks (UINT64_MAX = forever),
         * a3=out exit code. 1 done (reaped), 0 timeout. */
        uint64_t deadline = a2 == UINT64_MAX ? UINT64_MAX
                                             : pit_ticks() + a2;
        if (a1 > 0x7fffffffULL)
            return -TUSHI_ESRCH;
        for (;;) {
            task_t *o = task_by_pid((int)a1);
            if (!o || o->tgid != t->tgid || o == t)
                return -TUSHI_ESRCH;
            int code = 0, sig = 0;
            int rc = task_wait_nohang_ex((int)a1, &code, &sig);
            if (rc == 1) {
                if (a3 && copy_to_user(a3, &code, 4) != 0)
                    return -TUSHI_EFAULT;
                return 1;
            }
            if (rc < 0)
                return -TUSHI_ESRCH;
            if (pit_ticks() >= deadline)
                return 0;
            task_sleep(1);
        }
    }
    case TUSHI_SYS_WIN_EXIT_THREAD:
        process_close_fds_on_exit(t);
        task_exit((int)a1);
    case TUSHI_SYS_WIN_GET_TID:
        return t->id;
    case TUSHI_SYS_HWINFO: {
        tushi_hwinfo_t hw; /* stack: no shared static */
        hwinfo_fill(&hw);
        if (copy_to_user(a1, &hw, sizeof(hw)) != 0)
            return -TUSHI_EFAULT;
        return 0;
    }
    case TUSHI_SYS_SPAWN_EX:
        return sys_spawn_ex(a1, a2, a3, a4);
    case TUSHI_SYS_FB_CLAIM:
        return sys_fb_claim(a1);
    case TUSHI_SYS_FB_OWNER:
        return sys_fb_owner();
    case TUSHI_SYS_INPUT_READ:
        return sys_input_read(a1, a2);
    case TUSHI_SYS_SHM_CREATE:
        return sys_shm_create(a1, a2);
    case TUSHI_SYS_SHM_MAP:
        return sys_shm_map_for(a1, 0, a2);
    case TUSHI_SYS_SHM_MAP_FOR:
        return sys_shm_map_for(a1, a2, a3);
    case TUSHI_SYS_SHM_UNMAP:
        return sys_shm_unmap(a1);
    case TUSHI_SYS_PROC_LIST:
        return sys_proc_list(a1, a2);
    case TUSHI_SYS_TIME:
        return sys_time(a1);
    case TUSHI_SYS_IPC_RECV_TMO:
        return sys_ipc_recv_tmo(a1, a2, 0);
    case TUSHI_SYS_WAIT_NOHANG:
        return sys_wait_nohang(a1, a2);
    case TUSHI_SYS_SYSINFO:
        return sys_sysinfo(a1);
    case TUSHI_SYS_IPC_TRYSEND:
        return sys_ipc_trysend(a1, a2, a3);
    case TUSHI_SYS_SETUID:
        if (t->uid != 0)
            return -TUSHI_EPERM;
        if (a1 > TUSHI_ID_MAX)
            return -TUSHI_EINVAL;
        t->uid = (int)a1;
        if (t->uid != 0)
            t->caps = 0; /* irreversible drop: caps gone, and
                            setuid back needs root we no longer are */
        return 0;
    case TUSHI_SYS_SETGID:
        if (t->uid != 0)
            return -TUSHI_EPERM;
        if (a1 > TUSHI_ID_MAX)
            return -TUSHI_EINVAL;
        t->gid = (int)a1;
        return 0;
    case TUSHI_SYS_NET_INFO:
        return sys_net_info(a1);
    case TUSHI_SYS_NET_PING: {
        cred_t c = current_cred();
        if (!cred_has_cap(&c, TUSHI_CAP_NET_RAW))
            return -TUSHI_EPERM;
        return net_ping((uint32_t)a1, 300) == 0 ? 0 : -TUSHI_EIO;
    }
    case TUSHI_SYS_DISK_INFO:
        return sys_disk_info(a1, a2);
    case TUSHI_SYS_DISK_READ:
        return sys_disk_rw(t, a1, a2, a3, a4, 0);
    case TUSHI_SYS_DISK_WRITE:
        return sys_disk_rw(t, a1, a2, a3, a4, 1);
    default:
        return -TUSHI_ENOSYS;
    }
}

void syscall_dispatch(syscall_frame_t *f)
{
    task_t *t = task_current();
    t->syscall_count++;
    sched_count_syscall();
    t->in_kernel++;
    int64_t ret = (t->personality == PERSONALITY_LINUX)
                      ? linux_dispatch(f)
                      : native_dispatch(f);
    t->in_kernel--;
    f->rax = (uint64_t)ret;
    /* Safe boundary: no kernel locks held here. Fatal signals and
     * group exit deferred by signal_tick while in_kernel land now. */
    if (t->group_exit_pending && t->personality != PERSONALITY_LINUX) {
        t->exit_signal = 0;
        task_exit(t->group_exit_code);
    }
    if (t->personality == PERSONALITY_LINUX)
        signal_deliver_syscall(f);
}
