/* Native syscall dispatch (M3, ADR-007). See tushi/syscall.h. */
#include <stddef.h>
#include "syscall.h"
#include "kernel.h"
#include "sched.h"
#include "process.h"
#include "hal.h"
#include "log.h"
#include "serial.h"
#include "pit.h"
#include "tushi/syscall.h"
#include "vfs.h"

/* Frame built by syscall_entry (arch/x86_64/switch.S). Field order
 * is the stack layout; do not reorder without updating the asm. */
typedef struct {
    uint64_t r15, r14, r13, r12, rbp, rbx;
    uint64_t r9, r8, r10, rdx, rsi, rdi;
    uint64_t rax; /* number in, return value out */
    uint64_t r11, rcx;
    uint64_t user_rsp;
} syscall_frame_t;

_Static_assert(offsetof(syscall_frame_t, rax) == 12 * 8, "frame rax");
_Static_assert(sizeof(syscall_frame_t) == 16 * 8, "frame size");

/* Per-CPU block reached RIP-relative from the entry stub (no
 * swapgs on single CPU; see switch.S). Not static: asm references
 * it by name. */
static mutex_t g_console_mutex;

struct {
    uint64_t kernel_rsp;
    uint64_t user_rsp_scratch;
} __attribute__((aligned(16))) g_percpu;

#define MSR_STAR 0xC0000081u
#define MSR_LSTAR 0xC0000082u
#define MSR_SFMASK 0xC0000084u
#define MSR_GS_BASE 0xC0000101u
#define MSR_KERNEL_GS_BASE 0xC0000102u
#define EFER_SCE (1ULL << 0)

void syscall_init(uint64_t init_kernel_rsp)
{
    g_percpu.kernel_rsp = init_kernel_rsp;
    mutex_init(&g_console_mutex);
    hal_wrmsr(MSR_KERNEL_GS_BASE, 0);
    hal_wrmsr(MSR_GS_BASE, 0); /* GS unused until SMP */
    /* STAR[47:32] kernel CS (SS = +8), STAR[63:48] sysret base:
     * CS = base+16|3 = 0x23, SS = base+8|3 = 0x1B (GDT layout). */
    hal_wrmsr(MSR_STAR, (0x10ULL << 48) | (0x08ULL << 32));
    hal_wrmsr(MSR_LSTAR, (uint64_t)(uintptr_t)syscall_entry);
    hal_wrmsr(MSR_SFMASK, 0x700); /* mask TF|IF|DF on entry */
    hal_wrmsr(HAL_MSR_EFER, hal_rdmsr(HAL_MSR_EFER) | EFER_SCE);
    klog(LOG_INFO, "syscall", "SYSCALL/SYSRET enabled");
}

void syscall_set_kernel_stack(uint64_t rsp)
{
    g_percpu.kernel_rsp = rsp;
}

void console_write(const char *buf, uint64_t len)
{
    mutex_lock(&g_console_mutex);
    for (uint64_t i = 0; i < len; i++) {
        if (buf[i] == '\n')
            serial_putc('\r');
        serial_putc(buf[i]);
    }
    mutex_unlock(&g_console_mutex);
}

static int64_t sys_write(uint64_t fd, uint64_t user_buf, uint64_t len)
{
    if (len > TUSHI_SYSCALL_MAX_TRANSFER)
        return -TUSHI_EINVAL;
    if (fd != 1)
        return fd > 0x7fffffffULL ? -TUSHI_EBADF
            : vfs_write(task_current(), (int)fd, user_buf, len);
    char buf[512]; /* per-task kernel stack: no shared buffer */
    uint64_t done = 0;
    mutex_lock(&g_console_mutex); /* whole write is atomic */
    while (done < len) {
        uint64_t chunk = len - done;
        if (chunk > sizeof(buf))
            chunk = sizeof(buf);
        if (copy_from_user(buf, user_buf + done, chunk) != 0) {
            mutex_unlock(&g_console_mutex);
            return done ? (int64_t)done : -TUSHI_EFAULT;
        }
        for (uint64_t i = 0; i < chunk; i++) {
            if (buf[i] == '\n')
                serial_putc('\r');
            serial_putc(buf[i]);
        }
        done += chunk;
    }
    mutex_unlock(&g_console_mutex);
    return (int64_t)done;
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
        dst = task_by_pid((int)pid); /* slot may have been reused */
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
        task_block_on(&dst->ipc_send_waiters); /* mailbox full */
        if (flags & (1ULL << 9))
            hal_sti();
    }
}

static int64_t sys_ipc_recv(uint64_t user_buf)
{
    /* Validate before blocking: a hostile pointer must error out
     * immediately, not after a message arrives. */
    if (!user_range_writable(user_buf, TUSHI_IPC_MSG_SIZE))
        return -TUSHI_EFAULT;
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
        task_block_on(&self->ipc_recv_waiters);
        if (flags & (1ULL << 9))
            hal_sti();
    }
}

void syscall_dispatch(syscall_frame_t *f)
{
    task_t *t = task_current();
    t->syscall_count++;
    sched_count_syscall();
    uint64_t num = f->rax;
    uint64_t a1 = f->rdi, a2 = f->rsi, a3 = f->rdx;
    int64_t ret;
    switch (num) {
    case TUSHI_SYS_WRITE:
        ret = sys_write(a1, a2, a3);
        break;
    case TUSHI_SYS_EXIT:
        task_exit((int)a1);
    case TUSHI_SYS_GETPID:
        ret = t->id;
        break;
    case TUSHI_SYS_YIELD:
        task_yield();
        ret = 0;
        break;
    case TUSHI_SYS_SLEEP:
        if (a1 > 100000)
            ret = -TUSHI_EINVAL;
        else {
            task_sleep(a1);
            ret = 0;
        }
        break;
    case TUSHI_SYS_IPC_SEND:
        ret = sys_ipc_send(a1, a2, a3);
        break;
    case TUSHI_SYS_IPC_RECV:
        ret = sys_ipc_recv(a1);
        break;
    case TUSHI_SYS_OPEN:
        ret = vfs_open(t, a1, a2);
        break;
    case TUSHI_SYS_READ:
        ret = a1 > 0x7fffffffULL ? -TUSHI_EBADF : vfs_read(t, (int)a1, a2, a3);
        break;
    case TUSHI_SYS_CLOSE:
        ret = a1 > 0x7fffffffULL ? -TUSHI_EBADF : vfs_close(t, (int)a1);
        break;
    case TUSHI_SYS_SEEK:
        ret = (a1 > 0x7fffffffULL || a3 > 2) ? -TUSHI_EBADF
            : vfs_seek(t, (int)a1, (int64_t)a2, (int)a3);
        break;
    case TUSHI_SYS_STAT:
        ret = vfs_stat(t, a1, a2);
        break;
    case TUSHI_SYS_LISTDIR:
        ret = vfs_listdir(t, a1, a2, a3);
        break;
    default:
        ret = -TUSHI_ENOSYS;
        break;
    }
    f->rax = (uint64_t)ret;
}
