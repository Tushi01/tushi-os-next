/* Scheduler, tasks, synchronisation (M3).
 *
 * Single CPU, preemptive round-robin on the PIT tick (100 Hz,
 * quantum 3 ticks), three priority levels (0 idle, 1 normal,
 * 2 high): the highest-priority runnable task wins, ties rotate.
 * A task is a kernel thread or a ring-3 process (process.c); both
 * have their own kernel stack and saved context. Blocking primitives
 * (mutex, semaphore, sleep, join, IPC) park the task on a wait queue
 * and schedule away; wakeup marks it runnable.
 *
 * Locking discipline (single CPU): spinlocks disable interrupts
 * (irqsave) so IRQ handlers and preemption cannot deadlock against
 * a holder; blocking mutexes must never be taken in IRQ context.
 */
#ifndef TUSHI_KERNEL_SCHED_H
#define TUSHI_KERNEL_SCHED_H

#include <stdint.h>
#include "ipc_ring.h"
#include "tushi/syscall.h"

#define TASK_MAX 32
#define TASK_NAME_MAX 16
#define TASK_FD_MAX 32
/* fd slot encoding (M11 fase 5): -1 closed, >=0 VFS open-file
 * index, FD_CONSOLE_BASE-fd = serial console, <=-1000 = pipe
 * endpoint (see compat.h). Slots 0..2 start as console. */
#define FD_CLOSED (-1)
#define FD_CONSOLE_BASE (-100)
#define PRIO_IDLE 0
#define PRIO_NORMAL 1
#define PRIO_HIGH 2

/* Process personality (M5/M6): which syscall ABI the task speaks.
 * Detected at exec: ELF with Tushi note = native, ELF without =
 * Linux, PE32+ = Windows. Kernel threads are PERSONALITY_NATIVE. */
enum personality {
    PERSONALITY_NATIVE = 0,
    PERSONALITY_LINUX = 1,
    PERSONALITY_WINDOWS = 2
};

enum task_state {
    TASK_FREE = 0,
    TASK_RUNNABLE,
    TASK_RUNNING,
    TASK_SLEEPING,
    TASK_BLOCKED,
    TASK_ZOMBIE,
    TASK_REAPING
};

/* Saved user context for fork/clone/thread resume: the child
 * task re-enters ring 3 through enter_user_frame (switch.S)
 * exactly where the parent's syscall would have returned. */
typedef struct {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rip, rflags, rsp;
    int valid;
} user_frame_t;

typedef struct task task_t;
/* --- spinlock (IRQ-safe) --- */
typedef struct { volatile uint32_t locked; } spinlock_t;
uint64_t spin_lock_irqsave(spinlock_t *l);
void spin_unlock_irqrestore(spinlock_t *l, uint64_t flags);

/* --- blocking mutex / semaphore (task context only) --- */
typedef struct {
    task_t *owner;
    task_t *wait_head, *wait_tail;
} mutex_t;
void mutex_init(mutex_t *m);
void mutex_lock(mutex_t *m);
void mutex_unlock(mutex_t *m);

typedef struct {
    int count;
    task_t *wait_head, *wait_tail;
} sem_t;
void sem_init(sem_t *s, int count);
void sem_wait(sem_t *s);
void sem_post(sem_t *s);

typedef struct task {
    int id; /* pid, >0 when in use */
    char name[TASK_NAME_MAX];
    enum task_state state;
    int priority;
    uint64_t rsp;        /* saved kernel stack pointer */
    uint64_t kstack_va;  /* slot base (guard page), 0 for init task */
    uint64_t kstack_top;
    uint64_t wake_tick;
    int exit_code;
    void (*entry)(void *);
    void *arg;
    struct task *wait_next;    /* wait-queue link */
    struct task *join_waiters; /* tasks waiting for this one to exit */
    int is_user;
    int personality;   /* enum personality (M5) */
    int uid;           /* 0 = root (M5); desktop/shell/apps run as
                          uid 1000 since M11 (ADR-010) */
    int gid;
    uint32_t caps;     /* TUSHI_CAP_* granted at spawn (M11) */
    int parent_pid;
    int pgid;          /* process group (M16): shared by threads,
                          inherited fork/spawn-from-user, own pid
                          for init-spawned; setpgid/setsid update
                          every thread of the group */
    int sid;           /* session id (M16), same sharing as pgid */
    int stopped;       /* job-control stop (M16): scheduler never
                          picks a stopped task; state keeps its
                          underlying RUNNABLE/SLEEPING/BLOCKED so
                          SIGCONT resumes exactly there */
    int stop_signal;   /* signal that stopped the process (leader) */
    int stop_reported; /* WUNTRACED already reported this stop */
    int cont_pending;  /* continued, WCONTINUED not yet reported */
    uint64_t job_seq;  /* bumped on stop/cont/exit: wait peek/commit
                          revalidation against a racing transition */
    int did_exec;      /* execve/spawn image: parent setpgid on an
                          exec'd child is EACCES (Linux rule) */
    int orphaned;      /* parent died: reparented to init, idle reaps */
    int session_leader; /* spawned directly by init (parent_pid==1 at
                           creation, never set by reparenting): the
                           only identity serviced trusts (review) */
    uint64_t fs_base;  /* MSR_FS_BASE, Linux TLS (M6) */
    uint64_t gs_base;  /* MSR_GS_BASE, Windows TEB (M5/M6) */
    uint64_t pml4_phys;
    void *proc; /* process_t when is_user */
    uint64_t syscall_count;
    uint64_t cpu_ticks; /* PIT ticks run (M7 task manager) */
    uint64_t children_cpu_ticks; /* exited children's cpu_ticks,
                                    accumulated at zombie time for
                                    getrusage(RUSAGE_CHILDREN) */
    ipc_ring_t mailbox;
    struct task *ipc_send_waiters;
    struct task *ipc_recv_waiters;
    /* fd table (M13): pointers, so threads of one process share
     * the process_t table (CLONE_FILES semantics, always on for
     * threads like CLONE_FS/SIGHAND). Kernel tasks and tasks
     * before proc attach use their own storage. */
    int *fds;
    int *fd_flags;
    int fds_own[TASK_FD_MAX];
    int fd_flags_own[TASK_FD_MAX];
    /* Per-process fd-table mutex (review M13 H1): threads point
     * at process_t.fd_mutex, kernel tasks at fd_mutex_own.
     * Lock order, declared: fd_mutex -> g_fs_mutex (vfs.c) and
     * fd_mutex -> pipe cli sections; never the reverse. No code
     * holding g_fs_mutex may take an fd_mutex. */
    mutex_t *fd_mutex;
    mutex_t fd_mutex_own;
    int tgid;              /* thread-group leader pid (= id if leader) */
    int is_thread;         /* shares process_t with the leader */
    int exit_signal;       /* signal that killed it, 0 = exited */
    uint64_t pending_signals;  /* bit (sig-1), Linux personality */
    uint64_t blocked_signals;  /* sigprocmask */
    uint64_t altstack_sp;      /* sigaltstack (131): per-thread
                                  alternate signal stack, 0 =
                                  disabled. Inherited by fork,
                                  reset by execve, NOT inherited
                                  by clone threads (Linux). */
    uint64_t altstack_size;
    uint64_t clear_tid_addr;   /* CLONE_CHILD_CLEARTID / set_tid_address */
    uint64_t robust_list;      /* set_robust_list head (M13):
                                  stored/reported, never walked
                                  (declared: robust mutex owner
                                  death is not recovered) */
    uint64_t robust_list_len;
    int group_exit_code;       /* exit_group propagation to threads */
    int group_exit_pending;
    char cwd[128];         /* cwd, absolute normalized (M12).
                              Shared by all threads of the process:
                              chdir/umask update every task with
                              the same tgid+proc (CLONE_FS semantics
                              always on, declared). */
    uint32_t cwd_inode;    /* identity of the cwd directory:
                              inode+generation captured at chdir
                              and revalidated on resolve/getcwd,
                              so a replaced/removed+recreated cwd
                              is an honest ENOENT, never a silent
                              redirect to another directory.
                              0 = default "/" not yet captured. */
    uint32_t cwd_generation;
    int cwd_valid;         /* 0 = explicitly invalidated (rename
                              could not rewrite it within 128
                              bytes, or identity mismatch) */
    int umask;             /* file creation mask (M12), shared
                              across threads like cwd */
    int dumpable;          /* prctl PR_SET_DUMPABLE (M12) */
    int no_new_privs;      /* prctl PR_SET_NO_NEW_PRIVS (M12) */
    int in_kernel;         /* inside syscall_dispatch: signal_tick
                              must not force-terminate here, the task
                              may hold a kernel mutex (review) */
    user_frame_t resume; /* fork/clone/thread entry frame */
    uint8_t fxsave[512] __attribute__((aligned(16)));
} task_t;

/* --- scheduler core --- */
/* Turn the current context into the init task and create the idle
 * task. Call once, interrupts on, after PIT init. */
void sched_init(uint64_t init_kstack_top);
task_t *task_current(void);
task_t *task_by_pid(int pid);
/* Slot i in [0,TASK_MAX): task or NULL when free (M12 execve
 * de-exec thread scan). Caller must tolerate state changes. */
task_t *task_by_index(int i);
int task_count_active(void);
uint64_t sched_total_syscalls(void);
void sched_count_syscall(void);

/* Create a kernel thread. Returns pid or -1. */
int task_create_kernel(const char *name, void (*entry)(void *),
                       void *arg, int priority);
/* Allocate a task slot + kernel stack without starting it (process.c
 * fills in the rest, then task_start). Returns NULL when full. */
task_t *task_alloc(const char *name, int priority);
void task_start(task_t *t);

void task_yield(void);
void task_sleep(uint64_t ticks);
void task_set_priority(task_t *t, int priority);
_Noreturn void task_exit(int code);
/* Block until pid exits, reap it (frees stack/process resources),
 * store exit code. 0 ok, -1 no such task. */
int task_wait(int pid, int *exit_code_out);
/* Non-blocking wait (M7): 1 = reaped, 0 = still running,
 * -1 = no such task / reap already claimed. */
int task_wait_nohang(int pid, int *exit_code_out);
/* As task_wait_nohang, also reporting the killing signal (0 when
 * the task exited normally) for Linux wait4 status encoding. */
int task_wait_nohang_ex(int pid, int *exit_code_out, int *signal_out);
/* Mark a non-current task zombie with a killing signal (fatal
 * signal delivery from the tick). Caller holds cli. Only for
 * RUNNABLE/SLEEPING tasks: blocked tasks are never force-killed
 * because they may hold kernel locks. */
void task_force_terminate(task_t *t, int sig, int code);
void task_group_exit(task_t *t, int code);
/* Linux wait4 helper: find a child of parent_pid (pid > 0 for a
 * specific child, -1 for any). Returns 1 when a zombie child was
 * reaped (*child_pid/code/signal filled), 0 when children exist
 * but none is a zombie, -1 when there is no such child. */
int task_wait_child(int parent_pid, int pid, int *child_pid,
                    int *code_out, int *signal_out);
/* Claim variant (review): like task_wait_child but a zombie
 * child is only claimed (TASK_REAPING), not reaped, so the
 * caller can copy the status to user first; on copy failure
 * task_wait_child_unclaim makes it waitable again (status not
 * lost), on success task_wait_child_finish reaps it. Also
 * reports the child's uid (waitid si_uid). */
int task_wait_child_claim(int parent_pid, int pid, int *child_pid,
                          int *code_out, int *signal_out,
                          int *uid_out);
void task_wait_child_unclaim(int child_pid);
void task_wait_child_finish(int child_pid);
/* M16 job-control wait events. Selector: kind 0 = any child,
 * 1 = pid, 2 = process group. want bits: 1 exit, 2 stopped,
 * 4 continued. Peek returns 1 with *ev filled (a zombie child is
 * claimed TASK_REAPING like task_wait_child_claim; stopped/
 * continued events are NOT consumed), 0 when matching children
 * exist but no wanted event, -1 when no matching child exists.
 * The caller copies the status to user, then commits: commit
 * reaps a zombie or marks a stop/continue reported, and fails
 * (-1) when job_seq moved under it (the caller re-peeks and
 * re-copies, so a reported status is never stale). On copy
 * failure the caller unclaims (zombie waitable again; stop/
 * continue were never consumed). */
#define WAIT_SEL_ANY 0
#define WAIT_SEL_PID 1
#define WAIT_SEL_PGID 2
#define WAIT_WANT_EXIT 1
#define WAIT_WANT_STOP 2
#define WAIT_WANT_CONT 4
#define WAIT_EV_EXIT 0
#define WAIT_EV_STOP 1
#define WAIT_EV_CONT 2
typedef struct {
    int child_pid;
    int kind;   /* WAIT_EV_* */
    int code;   /* exit code (exit events) */
    int signal; /* killing/stop signal, 18 for continued */
    int uid;
    uint64_t seq;
} wait_event_t;
int task_wait_child_peek(int parent_pid, int sel_kind, int sel_id,
                         int want, wait_event_t *ev);
int task_wait_child_commit(const wait_event_t *ev);
void task_wait_child_abort(const wait_event_t *ev);
/* Snapshot up to max tasks into out (M7 task manager). Returns
 * the number of entries written. */
int sched_snapshot(tushi_proc_info_t *out, int max);

/* Called from the PIT IRQ handler (IF=0). Wakes sleepers, accounts
 * the quantum and preempts when it expires. Sends its own EOI
 * before switching (the dispatcher EOI afterwards is a no-op). */
void sched_tick(void);
void schedule(void);

/* Wait-queue helpers for IPC/process code. Caller holds cli. */
void task_block_on(task_t **head);
void task_wake_one(task_t **head);
void task_wake_all(task_t **head);

/* asm (arch/x86_64/switch.S) */
void context_switch(uint64_t *old_rsp, uint64_t new_rsp);
void task_trampoline(void);

#endif
