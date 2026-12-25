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
#define TASK_FD_MAX 16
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
    int orphaned;      /* parent died: idle reaps when zombie */    /* spawner pid, 0 for kernel-created (M5) */
    uint64_t fs_base;  /* MSR_FS_BASE, Linux TLS (M6) */
    uint64_t gs_base;  /* MSR_GS_BASE, Windows TEB (M5/M6) */
    uint64_t pml4_phys;
    void *proc; /* process_t when is_user */
    uint64_t syscall_count;
    uint64_t cpu_ticks; /* PIT ticks run (M7 task manager) */
    ipc_ring_t mailbox;
    struct task *ipc_send_waiters;
    struct task *ipc_recv_waiters;
    int fds[TASK_FD_MAX]; /* VFS open-file indices, -1 = closed (M4) */
    uint8_t fxsave[512] __attribute__((aligned(16)));
} task_t;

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

/* --- scheduler core --- */
/* Turn the current context into the init task and create the idle
 * task. Call once, interrupts on, after PIT init. */
void sched_init(uint64_t init_kstack_top);
task_t *task_current(void);
task_t *task_by_pid(int pid);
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
