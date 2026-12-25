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

/* Frame built by syscall_entry (arch/x86_64/switch.S). */
typedef struct {
    uint64_t r15, r14, r13, r12, rbp, rbx;
    uint64_t r9, r8, r10, rdx, rsi, rdi;
    uint64_t rax;
    uint64_t r11, rcx;
    uint64_t user_rsp;
} syscall_frame_t;

_Static_assert(offsetof(syscall_frame_t, rax) == 12 * 8, "frame rax");
_Static_assert(sizeof(syscall_frame_t) == 16 * 8, "frame size");

static task_t *g_console_waiters;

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
    task_wake_all(&g_console_waiters);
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

/* Blocking stdin read from the serial ring. Returns bytes read
 * (>=1) or negative error. Line discipline is the shell's job. */
static int64_t console_read(uint64_t user_buf, uint64_t len)
{
    if (len == 0)
        return 0;
    if (len > TUSHI_SYSCALL_MAX_TRANSFER)
        return -TUSHI_EINVAL;
    if (!user_range_writable(user_buf, len))
        return -TUSHI_EFAULT;
    char buf[256];
    uint64_t want = len < sizeof(buf) ? len : sizeof(buf);
    uint64_t got = 0;
    for (;;) {
        uint64_t flags = hal_read_rflags();
        hal_cli();
        while (got < want) {
            int c = serial_rx_getc();
            if (c < 0)
                break;
            buf[got++] = (char)c;
            if (c == '\n' || c == '\r')
                break; /* return a line at a time */
        }
        if (got > 0) {
            if (flags & (1ULL << 9))
                hal_sti();
            break;
        }
        task_block_on(&g_console_waiters);
        if (flags & (1ULL << 9))
            hal_sti();
    }
    if (copy_to_user(user_buf, buf, got) != 0)
        return -TUSHI_EFAULT;
    return (int64_t)got;
}

static int64_t sys_write(uint64_t fd, uint64_t user_buf, uint64_t len)
{
    if (len > TUSHI_SYSCALL_MAX_TRANSFER)
        return -TUSHI_EINVAL;
    if (fd == 1 || fd == 2) {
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
    if (fd > 0x7fffffffULL)
        return -TUSHI_EBADF;
    return vfs_write(task_current(), (int)fd, user_buf, len);
}

static int64_t sys_read(uint64_t fd, uint64_t user_buf, uint64_t len)
{
    if (fd == 0)
        return console_read(user_buf, len);
    if (fd > 0x7fffffffULL)
        return -TUSHI_EBADF;
    return vfs_read(task_current(), (int)fd, user_buf, len);
}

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
    for (;;) {
        uint64_t flags = hal_read_rflags();
        hal_cli();
        dst = task_by_pid((int)pid);
        if (!dst || !dst->is_user || dst->state == TASK_ZOMBIE ||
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
    tushi_ipc_msg_t msg;
    memset(&msg, 0, sizeof(msg));
    msg.sender = task_current()->id;
    msg.len = len;
    if (len && copy_from_user(msg.data, user_buf, len) != 0)
        return -TUSHI_EFAULT;
    uint64_t flags = hal_read_rflags();
    hal_cli();
    task_t *dst = task_by_pid((int)pid);
    int64_t rc;
    if (!dst || !dst->is_user || dst->state == TASK_ZOMBIE ||
        dst->state == TASK_REAPING)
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

/* ---------------- Linux personality (M6) ----------------
 * Translation onto native machinery. Errors are real Linux errno
 * values, negated. Anything not implemented returns -ENOSYS,
 * never fake success. See docs/COMPAT-LINUX.md for the table. */
#define L_EPERM 1
#define L_ENOENT 2
#define L_EIO 5
#define L_EBADF 9
#define L_EAGAIN 11
#define L_ENOMEM 12
#define L_EACCES 13
#define L_EFAULT 14
#define L_EEXIST 17
#define L_ENOTDIR 20
#define L_EISDIR 21
#define L_EINVAL 22
#define L_ENOSPC 28
#define L_EROFS 30
#define L_ENOSYS 38
#define L_ENOTEMPTY 39
#define L_ENOTTY 25
#define L_ESRCH 3
#define L_ETIMEDOUT 110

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
    default: return -L_EIO;
    }
}

/* Linux open flags -> native. access mode in low 2 bits. */
static int64_t linux_open(uint64_t user_path, uint64_t lflags)
{
    uint64_t flags = 0;
    switch (lflags & 3) {
    case 0: flags |= TUSHI_OPEN_READ_ONLY; break;
    case 1: flags |= TUSHI_OPEN_WRITE_ONLY; break;
    case 2: break; /* RDWR */
    default: return -L_EINVAL;
    }
    if (lflags & 0100) /* O_CREAT */
        flags |= TUSHI_OPEN_CREATE;
    if (lflags & 01000) /* O_TRUNC */
        flags |= TUSHI_OPEN_TRUNC;
    if (lflags & 02000) /* O_APPEND: seek to end after open */
        flags |= 0x100; /* handled below via marker bit */
    if ((lflags & 0200) && (lflags & 0100)) { /* O_EXCL|O_CREAT */
        char path[128];
        uint64_t i = 0;
        for (; i < sizeof(path) - 1; i++) {
            char c;
            if (copy_from_user(&c, user_path + i, 1) != 0)
                return -L_EFAULT;
            path[i] = c;
            if (c == '\0')
                break;
        }
        if (i == sizeof(path) - 1)
            return -L_EINVAL;
        tushi_stat_t st;
        if (vfs_stat_kernel(path, &st) == 0)
            return -L_EEXIST;
    }
    int64_t fd = vfs_open(task_current(), user_path,
                          flags & ~0x100ULL);
    if (fd >= 0 && (flags & 0x100))
        vfs_seek(task_current(), (int)fd, 0, TUSHI_SEEK_END);
    return linux_err(fd);
}

/* struct stat (x86-64 Linux, 144 bytes) filled from tushi_stat. */
static int64_t linux_stat_common(uint64_t user_path, uint64_t user_buf,
                                 int by_fd, uint64_t fd)
{
    tushi_stat_t st;
    if (by_fd) {
        if (fd <= 2) {
            memset(&st, 0, sizeof(st));
            st.is_dir = 0;
            st.perms = 0666;
            st.inode = fd + 1;
        } else {
            /* No fd->path stat in VFS; use seek-end for size is
             * destructive, so report minimal honest stat via
             * listdir-style lookup is unavailable: ENOSYS. */
            (void)fd;
            return -L_ENOSYS;
        }
    } else {
        char path[128];
        uint64_t i = 0;
        for (; i < sizeof(path) - 1; i++) {
            char c;
            if (copy_from_user(&c, user_path + i, 1) != 0)
                return -L_EFAULT;
            path[i] = c;
            if (c == '\0')
                break;
        }
        if (i == 0 || i == sizeof(path) - 1)
            return -L_EINVAL;
        int rc = vfs_stat_kernel(path, &st);
        if (rc != 0)
            return linux_err(rc);
    }
    uint8_t buf[144];
    memset(buf, 0, sizeof(buf));
    uint64_t mode = (st.is_dir ? 0040000u : 0100000u) | (st.perms & 0777);
    uint64_t nlink = 1;
    uint64_t blksize = 4096;
    uint64_t blocks = (st.size + 511) / 512;
    memcpy(buf + 0, &(uint64_t){1}, 8);        /* st_dev */
    memcpy(buf + 8, &st.inode, 8);             /* st_ino */
    memcpy(buf + 16, &nlink, 8);               /* st_nlink */
    memcpy(buf + 24, &mode, 4);                /* st_mode (u32) */
    memcpy(buf + 48, &st.size, 8);             /* st_size */
    memcpy(buf + 56, &blksize, 8);             /* st_blksize */
    memcpy(buf + 64, &blocks, 8);              /* st_blocks */
    if (copy_to_user(user_buf, buf, sizeof(buf)) != 0)
        return -L_EFAULT;
    return 0;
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
        for (uint64_t i = 0; i < chunk; i++) {
            g_random_state ^= g_random_state << 13;
            g_random_state ^= g_random_state >> 7;
            g_random_state ^= g_random_state << 17;
            buf[i] = (uint8_t)(g_random_state >> 32);
        }
        if (copy_to_user(user_buf + done, buf, chunk) != 0)
            return -L_EFAULT;
        done += chunk;
    }
    return (int64_t)len;
}

static int64_t linux_dispatch(syscall_frame_t *f)
{
    task_t *t = task_current();
    uint64_t num = f->rax;
    uint64_t a1 = f->rdi, a2 = f->rsi, a3 = f->rdx;
    uint64_t a4 = f->r10, a5 = f->r8;
    (void)a5;
    switch (num) {
    case 0: /* read */
        return linux_err(sys_read(a1, a2, a3));
    case 1: /* write */
        return linux_err(sys_write(a1, a2, a3));
    case 2: /* open */
        return linux_open(a1, a2);
    case 3: /* close */
        if (a1 <= 2)
            return 0; /* std fds: closing is a no-op here */
        return linux_err(a1 > 0x7fffffffULL ? -TUSHI_EBADF
                         : vfs_close(t, (int)a1));
    case 4: /* stat */
        return linux_stat_common(a1, a2, 0, 0);
    case 5: /* fstat */
        return linux_stat_common(0, a2, 1, a1);
    case 8: /* lseek */
        if (a1 <= 2)
            return -L_EINVAL; /* ESPIPE would be 29; keep EINVAL */
        return linux_err(a1 > 0x7fffffffULL ? -TUSHI_EBADF
                         : vfs_seek(t, (int)a1, (int64_t)a2, (int)a3));
    case 9: { /* mmap: anonymous private only */
        uint64_t len = a2, prot = a3, flags = a4;
        if (!(flags & 0x20)) /* MAP_ANONYMOUS required */
            return -L_ENOSYS; /* file mmap not implemented */
        if (flags & 0x01) /* MAP_SHARED unsupported */
            return -L_ENOSYS;
        if ((flags & 0x10) && a1 != 0) /* MAP_FIXED at addr */
            return -L_ENOSYS;
        uint64_t nprot = 0;
        if (prot & 1)
            nprot |= TUSHI_PROT_READ;
        if (prot & 2)
            nprot |= TUSHI_PROT_WRITE;
        if (prot & 4)
            nprot |= TUSHI_PROT_EXEC;
        int64_t r = process_mmap(len, nprot);
        return r < 0 ? linux_err(r) : r;
    }
    case 10: /* mprotect: not implemented honestly */
        return -L_ENOSYS;
    case 11: /* munmap */
        return linux_err(process_munmap(a1, a2));
    case 12: /* brk */
        return process_brk(a1);
    case 16: /* ioctl */
        return -L_ENOTTY;
    case 20: { /* writev */
        if (a3 > 64)
            return -L_EINVAL;
        int64_t total = 0;
        for (uint64_t i = 0; i < a3; i++) {
            uint64_t iov[2];
            if (copy_from_user(iov, a2 + i * 16, 16) != 0)
                return total ? total : -L_EFAULT;
            int64_t r = sys_write(a1, iov[0], iov[1]);
            if (r < 0)
                return total ? total : linux_err(r);
            total += r;
            if ((uint64_t)r < iov[1])
                break;
        }
        return total;
    }
    case 21: { /* access */
        char path[128];
        uint64_t i = 0;
        for (; i < sizeof(path) - 1; i++) {
            char c;
            if (copy_from_user(&c, a1 + i, 1) != 0)
                return -L_EFAULT;
            path[i] = c;
            if (c == '\0')
                break;
        }
        if (i == sizeof(path) - 1)
            return -L_EINVAL;
        tushi_stat_t st;
        int rc = vfs_stat_kernel(path, &st);
        if (rc != 0)
            return linux_err(rc);
        {
            cred_t c = current_cred();
            uint32_t need = ((a2 & 4) ? 4u : 0u) |
                            ((a2 & 2) ? 2u : 0u) |
                            ((a2 & 1) ? 1u : 0u);
            if (!cred_perm_ok(&c, st.perms, st.owner_uid,
                              st.owner_gid, need))
                return -L_EACCES;
        }
        return 0;
    }
    case 24: /* sched_yield */
        task_yield();
        return 0;
    case 35: { /* nanosleep */
        uint64_t ts[2];
        if (copy_from_user(ts, a1, 16) != 0)
            return -L_EFAULT;
        uint64_t ticks = ts[0] * 100 + ts[1] / 10000000ULL;
        if (ticks > 100000)
            ticks = 100000;
        task_sleep(ticks);
        return 0;
    }
    case 39: /* getpid */
        return t->id;
    case 60: /* exit */
    case 231: /* exit_group */
        task_exit((int)a1);
    case 63: { /* uname */
        char buf[6 * 65];
        memset(buf, 0, sizeof(buf));
        const char *fields[6] = {"TushiOS", "tushi-next", "0.6.0",
                                 "M6", "x86_64", ""};
        for (int i = 0; i < 6; i++) {
            uint64_t n = kstrlen(fields[i]);
            memcpy(buf + i * 65, fields[i], (size_t)n);
        }
        if (copy_to_user(a1, buf, sizeof(buf)) != 0)
            return -L_EFAULT;
        return 0;
    }
    case 79: { /* getcwd */
        if (a2 < 2)
            return -L_EINVAL;
        if (copy_to_user(a1, "/", 2) != 0)
            return -L_EFAULT;
        return 2;
    }
    case 80: /* chdir: only "/" exists as cwd */
        return -L_ENOSYS;
    case 83: /* mkdir */
        return linux_err(vfs_mkdir(t, a1));
    case 87: /* unlink */
        return linux_err(vfs_unlink(t, a1));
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
        return -L_EINVAL;
    }
    case 202: { /* futex: single-thread minimal */
        uint32_t val = 0;
        if (copy_from_user(&val, a1, 4) != 0)
            return -L_EFAULT;
        int op = (int)(a2 & 0x7f);
        if (op == 0) { /* FUTEX_WAIT */
            if (val != (uint32_t)a3)
                return -L_EAGAIN;
            return -L_ETIMEDOUT; /* no waker exists yet */
        }
        if (op == 1) /* FUTEX_WAKE: nobody waiting */
            return 0;
        return -L_ENOSYS;
    }
    case 218: /* set_tid_address */
        return t->id;
    case 228: { /* clock_gettime */
        uint64_t ticks = pit_ticks();
        uint64_t ts[2];
        ts[0] = ticks / 100;
        ts[1] = (ticks % 100) * 10000000ULL;
        if (copy_to_user(a2, ts, 16) != 0)
            return -L_EFAULT;
        return 0;
    }
    case 257: { /* openat */
        if ((int64_t)a1 != -100) /* AT_FDCWD only */
            return -L_ENOSYS;
        return linux_open(a2, a3);
    }
    case 262: { /* newfstatat */
        if ((int64_t)a1 != -100)
            return -L_ENOSYS;
        return linux_stat_common(a2, a3, 0, 0);
    }
    case 273: /* set_robust_list */
        return 0;
    case 302: /* prlimit64: not implemented honestly */
        return -L_ENOSYS;
    case 318: /* getrandom */
        return linux_getrandom(a1, a2);
    default:
        return -L_ENOSYS;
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
        if (a1 <= 2)
            return 0;
        return a1 > 0x7fffffffULL ? -TUSHI_EBADF
                                  : vfs_close(t, (int)a1);
    case TUSHI_SYS_SEEK:
        return (a1 > 0x7fffffffULL || a3 > 2)
                   ? -TUSHI_EBADF
                   : vfs_seek(t, (int)a1, (int64_t)a2, (int)a3);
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
    case TUSHI_SYS_HWINFO: {
        static tushi_hwinfo_t hw;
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
    int64_t ret = (t->personality == PERSONALITY_LINUX)
                      ? linux_dispatch(f)
                      : native_dispatch(f);
    f->rax = (uint64_t)ret;
}
