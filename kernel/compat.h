/* Compatibility runtime (M11 fase 5): pipes, Linux signals,
 * futexes and the fd-object routing shared by the native and
 * Linux dispatchers. The PE/ELF loaders stay in process.c; the
 * Linux syscall table stays in syscall.c and calls into here.
 *
 * fd slot encoding (task_t.fds[]): -1 closed, >=0 VFS open-file
 * index (refcounted in vfs.c), FD_CONSOLE_BASE-fd = serial
 * console, <=-1000 = pipe endpoint. */
#ifndef TUSHI_KERNEL_COMPAT_H
#define TUSHI_KERNEL_COMPAT_H

#include <stdint.h>
#include "sched.h"
#include "process.h"
#include "idt.h" /* regs_t */

#define FD_FLAG_NONBLOCK 1
#define FD_FLAG_CLOEXEC  2
/* O_PATH/O_SEARCH fd (SWARM2 track D, guided by GNU tar -C):
 * names a file/dir for fchdir/openat/fstat only; read,
 * write, seek and getdents on it are EBADF like Linux. */
#define FD_FLAG_PATH     4

#define FD_PIPE_BASE (-1000)
#define FD_IS_PIPE(v) ((v) <= FD_PIPE_BASE && (v) > FD_PIPE_BASE - 64)
/* IPC/socket objects: FD_IPC_BASE.. in ipc_sock.h (track D) */
#define FD_PIPE_IDX(v) ((-(v) + FD_PIPE_BASE) / 2)
#define FD_PIPE_END(v) ((-(v) + FD_PIPE_BASE) % 2) /* 0 read, 1 write */
#define FD_PIPE_ENCODE(idx, end) (FD_PIPE_BASE - ((idx) * 2 + (end)))
#define FD_IS_CONSOLE(v) ((v) <= FD_CONSOLE_BASE && (v) > FD_CONSOLE_BASE - 3)

/* The syscall frame built by syscall_entry (switch.S). Shared
 * with syscall.c so signal delivery / fork can rewrite the
 * user context that sysret will restore. */
struct syscall_frame {
    uint64_t r15, r14, r13, r12, rbp, rbx;
    uint64_t r9, r8, r10, rdx, rsi, rdi;
    uint64_t rax;
    uint64_t r11, rcx;
    uint64_t user_rsp;
};
typedef struct syscall_frame syscall_frame_t;

/* ---- fd objects ---- */
/* fd-table locking (review M13 H1). Lock order, declared:
 * per-process fd_mutex first, then g_fs_mutex inside vfs.c /
 * pipe cli sections; never the reverse, and nothing holding
 * g_fs_mutex takes an fd_mutex. fd_lock/fd_unlock expose the
 * table mutex for short check+flags sections (fcntl); the
 * caller must not call fd_close/fd_dup/pipe_create/vfs_open
 * while holding it (they take it themselves). */
void fd_lock(task_t *t);
void fd_unlock(task_t *t);
/* Pin the object behind fd: under fd_mutex capture the encoded
 * value + flags and take a reference (open-file / pipe), so a
 * sibling close+reuse cannot alias the operation onto a
 * different object. Returns the encoded value or FD_CLOSED.
 * Pair with fd_unpin. Console needs no reference. */
int fd_pin(task_t *t, int fd, int *flags_out);
void fd_unpin(int encoded);
/* Read/write/close/seek routed by fd object kind. Errors are
 * negative TUSHI_E* (incl. EPIPE/EINTR/ESPIPE). Blocking pipe
 * and console reads are interruptible by deliverable signals. */
int64_t fd_read(task_t *t, int fd, uint64_t user_buf, uint64_t len);
int64_t fd_write(task_t *t, int fd, uint64_t user_buf, uint64_t len);
/* Kernel-buffer write with fd_write routing/semantics
 * (sendfile out-fd: pipe/console/socket/file). */
int64_t fd_write_kernel(task_t *t, int fd, const uint8_t *kbuf,
                        uint64_t len);
int64_t fd_close(task_t *t, int fd);
int64_t fd_seek(task_t *t, int fd, int64_t offset, int whence);
/* Close every fd of a dying task (pipes + files + console). */
void fd_close_all(task_t *t);
/* Duplicate oldfd onto the lowest free slot >= min_fd (or onto
 * newfd when newfd >= 0, closing it first). Returns fd or
 * negative TUSHI_E*. cloexec sets FD_FLAG_CLOEXEC. */
int64_t fd_dup(task_t *t, int oldfd, int newfd, int min_fd, int cloexec);
/* Copy the fd table for fork/clone: every object refcount++. */
void fd_table_copy(task_t *dst, task_t *src);
/* Create a pipe; fds_out[0]=read end, [1]=write end. */
int64_t pipe_create(task_t *t, int flags, int fds_out[2]);
/* Readiness for poll: returns POLL* bits for this fd. */
int fd_poll(task_t *t, int fd, int events);
/* Data generation of the fd object (epoll ET edges). */
uint32_t fd_data_gen(task_t *t, int fd);
int fd_is_valid(task_t *t, int fd);
/* Bytes readable without blocking (FIONREAD), -1 unknown. */
int64_t fd_readable(task_t *t, int fd);

/* ---- Linux signals ---- */
/* 1 when a pending, unblocked signal has a handler or a fatal
 * default action (i.e. a blocking syscall should return EINTR
 * or the task should die). */
int signal_deliverable(task_t *t);
/* Send sig to a task (permission checked by caller). Returns
 * 0 or negative TUSHI_E*. SIGKILL/SIGSTOP cannot be blocked,
 * caught or ignored. M16 job control: a stop signal with the
 * default disposition stops the whole thread group (scheduler
 * never picks it) until SIGCONT, which resumes it even when
 * blocked/ignored and discards pending stop signals; SIGKILL
 * terminates a stopped process. Linux personality only:
 * stopping a native task is honest ENOSYS. */
int signal_send(task_t *dst, int sig);
/* 1 when sig is blocked or ignored for t (tty gate checks). */
int signal_blocked_or_ignored(task_t *t, int sig);
/* Park the current task while it is job-control stopped.
 * Called at syscall-return boundaries so kill(self,SIGSTOP)
 * stops before returning to user code. */
void signal_park_if_stopped(void);
/* Console tty foreground process group (M16): one serial
 * console, fg pgid claimed by tcsetpgrp, 0 = unclaimed (no
 * read gate). A stale fg group with no live member clears. */
int tty_fg_pgrp(void);
void tty_set_fg_pgrp(int pgid);
/* SIGTTIN gate for console/tty reads by a background Linux
 * process group: 0 ok, -TUSHI_EINTR (SIGTTIN sent, process
 * stops at the syscall boundary), -TUSHI_EIO when SIGTTIN is
 * blocked/ignored. Native tasks are not job-controlled. */
int tty_read_gate(task_t *t);
/* Deliver one pending signal at a syscall return boundary:
 * rewrites the frame to enter the handler, or terminates the
 * task for fatal defaults. Called by syscall_dispatch after
 * every Linux syscall. Never returns when terminating. */
void signal_deliver_syscall(syscall_frame_t *f);
/* Deliver at an exception boundary (SIGSEGV & friends from a
 * ring-3 fault, or a timer IRQ interrupting user code).
 * Returns 1 when regs were rewritten to enter a handler. */
int signal_deliver_regs(regs_t *r, int forced_sig);
/* rt_sigreturn: restore context from the signal frame at
 * f->user_rsp. Returns the restored rax or -EFAULT. */
int64_t signal_sigreturn(syscall_frame_t *f);
/* Tick hook, called by sched_tick for every task with IF off:
 * wakes sleepers with deliverable signals and force-terminates
 * runnable/sleeping tasks with fatal pending signals (blocked
 * tasks are left to their blocking loop, which returns EINTR
 * and then delivery terminates them). May not return when the
 * current task dies. */
void signal_tick(task_t *t, int is_current);
/* Timer-IRQ delivery to a spinning user task: idt.c captures the
 * interrupted pid before the tick handler (which may preempt)
 * and delivers only when the same task is still current. */
int signal_irq_current_pid(void);
void signal_irq_deliver(regs_t *r, int pid_before);

/* ---- futex ---- */
/* FUTEX_WAIT/WAKE on a user u32 in the current process.
 * Private semantics: keyed by (process, address). Wait is
 * interruptible and honours a relative timeout in ticks
 * (UINT64_MAX = forever). Returns 0, -EAGAIN (value mismatch),
 * -ETIMEDOUT as -TUSHI_EAGAIN with *timed_out set... see
 * implementation: returns negative TUSHI_E* except timeout
 * which returns 1. */
int64_t futex_wait(uint64_t user_addr, uint32_t expected,
                   uint64_t timeout_ticks, int shared);
int64_t futex_wake(uint64_t user_addr, int count, int shared);
/* Wake waiters on an address in another process (clear_tid). */
void futex_wake_process(process_t *p, uint64_t user_addr, int count);

#endif
