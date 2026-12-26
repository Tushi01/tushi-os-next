/* Scheduler, tasks, synchronisation (M3). See sched.h. */
#include <stddef.h>
#include "sched.h"
#include "kernel.h"
#include "hal.h"
#include "gdt.h"
#include "pic.h"
#include "pit.h"
#include "log.h"
#include "process.h"
#include "vfs.h"
#include "syscall.h"
#include "compat.h"

#define QUANTUM_TICKS 3
#define PAGE 4096ULL

static task_t g_tasks[TASK_MAX];
static task_t *g_current;
static task_t *g_idle;
static int g_next_pid = 1;
static int g_quantum_left;

/* ---------------- spinlock ---------------- */

uint64_t spin_lock_irqsave(spinlock_t *l)
{
    uint64_t flags = hal_read_rflags();
    hal_cli();
    while (__atomic_exchange_n(&l->locked, 1u, __ATOMIC_ACQUIRE))
        hal_pause();
    return flags;
}

void spin_unlock_irqrestore(spinlock_t *l, uint64_t flags)
{
    __atomic_store_n(&l->locked, 0u, __ATOMIC_RELEASE);
    if (flags & (1ULL << 9)) /* IF */
        hal_sti();
}

/* ---------------- wait queues ----------------
 * All queue manipulation happens with interrupts off (single CPU):
 * the caller cli's, links itself, marks BLOCKED and schedules;
 * schedule() re-enables according to the next task's saved flags. */

static void queue_push(task_t **head, task_t **tail, task_t *t)
{
    t->wait_next = NULL;
    if (*tail)
        (*tail)->wait_next = t;
    else
        *head = t;
    *tail = t;
}

static task_t *queue_pop(task_t **head, task_t **tail)
{
    task_t *t = *head;
    if (!t)
        return NULL;
    *head = t->wait_next;
    if (!*head)
        *tail = NULL;
    t->wait_next = NULL;
    return t;
}

static void queue_wake_one(task_t **head, task_t **tail)
{
    task_t *t = queue_pop(head, tail);
    if (t && t->state == TASK_BLOCKED)
        t->state = TASK_RUNNABLE;
}

void task_block_on(task_t **head)
{
    /* Append by walking: IPC queues are tiny and this keeps one
     * link field per task sufficient. Caller holds cli. */
    task_t **link = head;
    while (*link)
        link = &(*link)->wait_next;
    g_current->wait_next = NULL;
    *link = g_current;
    g_current->state = TASK_BLOCKED;
    schedule();
}

void task_wake_one(task_t **head)
{
    task_t *t = *head;
    if (!t)
        return;
    *head = t->wait_next;
    t->wait_next = NULL;
    if (t->state == TASK_BLOCKED)
        t->state = TASK_RUNNABLE;
}

void task_wake_all(task_t **head)
{
    task_t *t = *head;
    *head = NULL;
    while (t) {
        task_t *next = t->wait_next;
        t->wait_next = NULL;
        if (t->state == TASK_BLOCKED)
            t->state = TASK_RUNNABLE;
        t = next;
    }
}

/* ---------------- mutex / semaphore ---------------- */

void mutex_init(mutex_t *m)
{
    m->owner = NULL;
    m->wait_head = m->wait_tail = NULL;
}

void mutex_lock(mutex_t *m)
{
    for (;;) {
        uint64_t flags = hal_read_rflags();
        hal_cli();
        if (m->owner == g_current)
            panic("MUTEX RECURSIVE LOCK");
        if (!m->owner) {
            m->owner = g_current;
            if (flags & (1ULL << 9))
                hal_sti();
            return;
        }
        /* Park; on wakeup the owner slot is free (unlock clears it
         * before waking) and we retry — another task may win the
         * race, in which case we park again. */
        queue_push(&m->wait_head, &m->wait_tail, g_current);
        g_current->state = TASK_BLOCKED;
        schedule(); /* IF restored from our saved flags on resume */
        if (flags & (1ULL << 9))
            hal_sti();
    }
}

void mutex_unlock(mutex_t *m)
{
    uint64_t flags = hal_read_rflags();
    hal_cli();
    m->owner = NULL;
    queue_wake_one(&m->wait_head, &m->wait_tail);
    if (flags & (1ULL << 9))
        hal_sti();
}

void sem_init(sem_t *s, int count)
{
    s->count = count;
    s->wait_head = s->wait_tail = NULL;
}

void sem_wait(sem_t *s)
{
    for (;;) {
        uint64_t flags = hal_read_rflags();
        hal_cli();
        if (s->count > 0) {
            s->count--;
            if (flags & (1ULL << 9))
                hal_sti();
            return;
        }
        queue_push(&s->wait_head, &s->wait_tail, g_current);
        g_current->state = TASK_BLOCKED;
        schedule();
        if (flags & (1ULL << 9))
            hal_sti();
    }
}

void sem_post(sem_t *s)
{
    uint64_t flags = hal_read_rflags();
    hal_cli();
    s->count++;
    queue_wake_one(&s->wait_head, &s->wait_tail);
    if (flags & (1ULL << 9))
        hal_sti();
}

/* ---------------- task lifecycle ---------------- */

static void task_clear(task_t *t)
{
    uint8_t *b = (uint8_t *)t;
    for (uint64_t i = 0; i < sizeof(*t); i++)
        b[i] = 0;
    t->state = TASK_FREE;
    t->fds = t->fds_own;
    t->fd_flags = t->fd_flags_own;
    mutex_init(&t->fd_mutex_own);
    t->fd_mutex = &t->fd_mutex_own;
    for (int i = 0; i < TASK_FD_MAX; i++) {
        t->fds[i] = i < 3 ? FD_CONSOLE_BASE - i : FD_CLOSED;
        t->fd_flags[i] = 0;
    }
    t->cwd[0] = '/';
    t->cwd[1] = '\0';
    t->cwd_inode = 0; /* capture on first validated use */
    t->cwd_generation = 0;
    t->cwd_valid = 1;
    t->umask = 022;
    t->dumpable = 1;
    ipc_ring_init(&t->mailbox);
}

task_t *task_current(void) { return g_current; }

task_t *task_by_index(int i)
{
    if (i < 0 || i >= TASK_MAX || g_tasks[i].state == TASK_FREE)
        return NULL;
    return &g_tasks[i];
}

task_t *task_by_pid(int pid)
{
    for (int i = 0; i < TASK_MAX; i++)
        if (g_tasks[i].state != TASK_FREE && g_tasks[i].id == pid)
            return &g_tasks[i];
    return NULL;
}

/* Mark every other thread of t's process for group exit
 * (Linux exit_group / Win32 ExitProcess). Blocked threads are
 * woken; signal_tick / syscall return performs the exit. */
void task_group_exit(task_t *t, int code)
{
    for (int i = 0; i < TASK_MAX; i++) {
        task_t *o = &g_tasks[i];
        if (o == t || o->state == TASK_FREE ||
            o->state == TASK_ZOMBIE || o->tgid != t->tgid)
            continue;
        o->group_exit_code = code;
        o->group_exit_pending = 1;
        o->stopped = 0; /* exit_group resumes stopped threads
                            so they can actually exit (M16) */
        if (o->state == TASK_SLEEPING)
            o->state = TASK_RUNNABLE;
    }
}

int task_count_active(void)
{
    int n = 0;
    for (int i = 0; i < TASK_MAX; i++)
        if (g_tasks[i].state != TASK_FREE &&
            g_tasks[i].state != TASK_ZOMBIE)
            n++;
    return n;
}

static uint64_t g_syscall_total;
uint64_t sched_total_syscalls(void)
{
    return g_syscall_total;
}
void sched_count_syscall(void)
{
    g_syscall_total++;
}

task_t *task_alloc(const char *name, int priority)
{
    uint64_t flags = hal_read_rflags();
    hal_cli();
    task_t *t = NULL;
    int slot = -1;
    for (int i = 0; i < TASK_MAX; i++) {
        if (g_tasks[i].state == TASK_FREE) {
            t = &g_tasks[i];
            slot = i;
            break;
        }
    }
    if (!t) {
        if (flags & (1ULL << 9))
            hal_sti();
        return NULL;
    }
    task_clear(t);
    t->id = g_next_pid++;
    t->tgid = t->id;
    t->pgid = t->id; /* own group/session until inherited or
                         setpgid/setsid (M16) */
    t->sid = t->id;
    t->priority = priority < 0 ? 0 : priority > 2 ? 2 : priority;
    t->pml4_phys = kernel_pml4_phys();
    for (int i = 0; i < TASK_NAME_MAX - 1 && name[i]; i++)
        t->name[i] = name[i];

    /* Kernel stack in the shared half: guard page + KSTACK_PAGES. */
    t->kstack_va = KSTACK_BASE + (uint64_t)slot * KSTACK_SLOT;
    for (uint32_t i = 0; i < KSTACK_PAGES; i++) {
        uint64_t pa = frame_alloc_zero();
        if (!pa ||
            kernel_map(t->kstack_va + PAGE + i * PAGE, pa,
                       VMM_PRESENT | VMM_WRITE | VMM_NX | VMM_GLOBAL) != 0) {
            if (pa)
                frame_free(pa);
            for (uint32_t j = 0; j < i; j++) {
                uint64_t old = 0;
                if (kernel_unmap(t->kstack_va + PAGE + j * PAGE,
                                 &old) == 0) {
                    hal_invlpg(t->kstack_va + PAGE + j * PAGE);
                    frame_free(old);
                }
            }
            task_clear(t);
            if (flags & (1ULL << 9))
                hal_sti();
            return NULL; /* OOM is an error, not a panic */
        }
    }
    /* Fresh FPU state: zeroed FXSAVE area with reset FCW/MXCSR.
     * (fninit here would clobber the creator's own FPU state.) */
    *(uint16_t *)(t->fxsave + 0) = 0x037f;   /* FCW */
    *(uint32_t *)(t->fxsave + 24) = 0x1f80;  /* MXCSR */
    t->kstack_top = t->kstack_va + PAGE + KSTACK_PAGES * PAGE;

    /* Craft the initial context: context_switch pops
     * r15,r14,r13,r12,rbp,rbx,rflags then rets into the trampoline.
     * RFLAGS: IF=1, reserved bit 1 set. */
    uint64_t *sp = (uint64_t *)(uintptr_t)t->kstack_top;
    *--sp = (uint64_t)(uintptr_t)task_trampoline; /* return address */
    *--sp = 0x202;                                /* rflags */
    *--sp = 0;                                    /* rbx */
    *--sp = 0;                                    /* rbp */
    *--sp = 0;                                    /* r12 */
    *--sp = 0;                                    /* r13 */
    *--sp = 0;                                    /* r14 */
    *--sp = 0;                                    /* r15 */
    t->rsp = (uint64_t)(uintptr_t)sp;
    t->state = TASK_BLOCKED; /* until task_start */
    if (flags & (1ULL << 9))
        hal_sti();
    return t;
}

void task_start(task_t *t)
{
    uint64_t flags = hal_read_rflags();
    hal_cli();
    t->state = TASK_RUNNABLE;
    if (flags & (1ULL << 9))
        hal_sti();
}

int task_create_kernel(const char *name, void (*entry)(void *),
                       void *arg, int priority)
{
    task_t *t = task_alloc(name, priority);
    if (!t)
        return -1;
    t->entry = entry;
    t->arg = arg;
    task_start(t);
    return t->id;
}

/* First C code a fresh task runs (via task_trampoline asm). */
void task_trampoline_c(void)
{
    task_t *t = g_current;
    if (t->is_user)
        process_enter_current(); /* never returns */
    t->entry(t->arg);
    task_exit(0);
}

static void idle_entry(void *arg)
{
    (void)arg;
    for (;;) {
        /* Reap orphaned zombies (parent died without wait) so
         * task slots/frames cannot leak forever (review 2).
         * Also close zombie fd tables: exit via fatal signal /
         * fault cannot close fds in IRQ context, and a parent
         * reading a pipe waits for EOF before wait4 (BusyBox
         * command substitution), so the zombie must not hold
         * pipe ends until reap. Normal exit closes earlier in
         * the exit syscall; this is idempotent. */
        for (int i = 0; i < TASK_MAX; i++) {
            task_t *t = &g_tasks[i];
            /* Claim under cli (ZOMBIE -> REAPING) so a parent
             * wait4 cannot reap/reuse the slot while idle is
             * closing its fds; restore ZOMBIE after, the exit
             * status stays waitable (wait4 sees REAPING as
             * not-ready and retries). */
            uint64_t flags = hal_read_rflags();
            hal_cli();
            int claim = t->state == TASK_ZOMBIE && t->id > 1 &&
                        t->is_user;
            if (claim)
                t->state = TASK_REAPING;
            if (flags & (1ULL << 9))
                hal_sti();
            if (claim) {
                process_close_fds_on_exit(t);
                flags = hal_read_rflags();
                hal_cli();
                if (t->state == TASK_REAPING)
                    t->state = TASK_ZOMBIE;
                if (flags & (1ULL << 9))
                    hal_sti();
            }
            if (t->orphaned && t->state == TASK_ZOMBIE && t->id > 1)
                task_wait(t->id, NULL);
        }
        hal_hlt();
    }
}

void sched_init(uint64_t init_kstack_top)
{
    for (int i = 0; i < TASK_MAX; i++)
        task_clear(&g_tasks[i]);
    task_t *init = &g_tasks[0];
    init->id = g_next_pid++;
    init->tgid = init->id;
    init->pgid = init->id;
    init->sid = init->id;
    init->priority = PRIO_NORMAL;
    init->state = TASK_RUNNING;
    init->kstack_top = init_kstack_top;
    init->kstack_va = 0; /* boot stack, never freed */
    init->pml4_phys = kernel_pml4_phys();
    const char *name = "init";
    for (int i = 0; name[i]; i++)
        init->name[i] = name[i];
    g_current = init;
    g_quantum_left = QUANTUM_TICKS;

    int idle_pid = task_create_kernel("idle", idle_entry, NULL, PRIO_IDLE);
    if (idle_pid < 0)
        panic("IDLE TASK CREATE FAILED");
    g_idle = task_by_pid(idle_pid);
    klog(LOG_INFO, "sched", "scheduler up: init pid=%u idle pid=%u",
         (uint64_t)init->id, (uint64_t)idle_pid);
}

/* ---------------- scheduling ---------------- */

static task_t *pick_next(void)
{
    /* Highest priority runnable; rotate among equals by scanning
     * from just after the current task. Current stays if it is the
     * only runnable at its level and nothing higher exists. */
    task_t *best = NULL;
    int cur_slot = (int)(g_current - g_tasks);
    for (int k = 1; k <= TASK_MAX; k++) {
        task_t *t = &g_tasks[(cur_slot + k) % TASK_MAX];
        if (t->state != TASK_RUNNABLE || t->stopped)
            continue; /* job-control stopped: never picked (M16) */
        if (!best || t->priority > best->priority)
            best = t;
    }
    if (g_current->state == TASK_RUNNING && !g_current->stopped) {
        if (!best || best->priority < g_current->priority)
            return g_current;
        return best;
    }
    if (best)
        return best;
    return g_idle; /* always runnable */
}

void schedule(void)
{
    /* Interrupts off across the switch; each task's saved RFLAGS
     * (restored by context_switch) decides IF afterwards. */
    hal_cli();
    task_t *old = g_current;
    task_t *next = pick_next();
    if (next == old) {
        if (old->state == TASK_RUNNING)
            hal_sti();
        return;
    }
    if (old->state == TASK_RUNNING)
        old->state = TASK_RUNNABLE;
    next->state = TASK_RUNNING;
    g_current = next;
    g_quantum_left = QUANTUM_TICKS;
    gdt_set_rsp0(next->kstack_top);
    syscall_set_kernel_stack(next->kstack_top);
    __asm__ volatile("fxsave %0" : "=m"(old->fxsave));
    __asm__ volatile("fxrstor %0" : : "m"(next->fxsave));
    if (next->is_user) {
        /* Propagate any kernel-half PML4 entries created since the
         * process was created (new kernel regions). */
        uint64_t *dst = phys_ptr(next->pml4_phys);
        uint64_t *src = phys_ptr(kernel_pml4_phys());
        for (int i = 256; i < 512; i++)
            dst[i] = src[i];
    }
    if (next->pml4_phys != old->pml4_phys)
        hal_write_cr3(next->pml4_phys);
    /* Per-task FS/GS bases (M5/M6): Linux TLS lives in FS, the
     * Windows TEB in GS. Kernel code never uses FS/GS, and the
     * SYSCALL entry reaches its per-CPU block RIP-relative, so
     * carrying the user bases through kernel execution is safe on
     * this single CPU and avoids swapgs pairing hazards. */
    /* Unconditional: a task can zero the real base by loading a
     * selector, so the cached comparison is not trustworthy
     * (M5/M6 review finding 1). */
    hal_wrmsr(0xC0000100u, next->fs_base); /* MSR_FS_BASE */
    hal_wrmsr(0xC0000101u, next->gs_base); /* MSR_GS_BASE */
    context_switch(&old->rsp, next->rsp);
    /* Resumed here later, with our saved RFLAGS restored. */
}

void sched_tick(void)
{
    uint64_t now = pit_ticks();
    if (g_current)
        g_current->cpu_ticks++;
    for (int i = 0; i < TASK_MAX; i++) {
        task_t *t = &g_tasks[i];
        if (t->state == TASK_SLEEPING && now >= t->wake_tick)
            t->state = TASK_RUNNABLE;
    }
    /* M11 fase 5: deliverable signals wake sleepers early and
     * fatal pending signals terminate runnable/sleeping tasks
     * even when they never make another syscall. May not return
     * when the current task dies (EOI sent inside). */
    for (int i = 0; i < TASK_MAX; i++)
        signal_tick(&g_tasks[i], &g_tasks[i] == g_current);
    if (g_current && g_current != g_idle && g_current->stopped) {
        irq_eoi_tick();
        schedule(); /* stopped by signal_tick above (M16) */
        return;
    }
    if (!g_current || g_current == g_idle) {
        /* Idle: switch away as soon as anything is runnable. */
        if (g_current == g_idle && pick_next() != g_idle) {
            irq_eoi_tick();
            schedule();
        }
        return;
    }
    if (--g_quantum_left <= 0) {
        g_quantum_left = QUANTUM_TICKS;
        irq_eoi_tick(); /* before switching; dispatcher EOI is then a no-op */
        schedule();
    }
}

void task_yield(void)
{
    uint64_t flags = hal_read_rflags();
    schedule();
    if (flags & (1ULL << 9))
        hal_sti();
}

void task_sleep(uint64_t ticks)
{
    if (ticks == 0) {
        task_yield();
        return;
    }
    uint64_t flags = hal_read_rflags();
    hal_cli();
    if (ticks > (1ULL << 40))
        ticks = 1ULL << 40;
    g_current->wake_tick = pit_ticks() + ticks;
    g_current->state = TASK_SLEEPING;
    schedule();
    if (flags & (1ULL << 9))
        hal_sti();
}

void task_set_priority(task_t *t, int priority)
{
    t->priority = priority < 0 ? 0 : priority > 2 ? 2 : priority;
}

/* Caller holds cli. Shared by task_exit and fatal-signal
 * force-termination of a non-current task. */
static void task_become_zombie(task_t *t, int code, int sig)
{
    t->exit_code = code;
    t->exit_signal = sig;
    t->state = TASK_ZOMBIE;
    t->stopped = 0;
    t->cont_pending = 0;
    t->job_seq++;
    /* SIGCHLD to a Linux parent (M16; stop/cont notify the same
     * way from compat.c). Default disposition drops it at
     * delivery; a handler wakes a sleeping parent for EINTR. */
    if (!t->is_thread && t->parent_pid > 0 &&
        t->parent_pid != t->id) {
        task_t *par = task_by_pid(t->parent_pid);
        if (par && par->is_user &&
            par->personality == PERSONALITY_LINUX) {
            par->pending_signals |= 1ULL << (17 - 1);
            if (par->state == TASK_SLEEPING)
                par->state = TASK_RUNNABLE;
        }
    }
    /* RUSAGE_CHILDREN accounting: credit the parent (threads
     * are not waitable children and do not count). */
    if (!t->is_thread && t->parent_pid > 0 &&
        t->parent_pid != t->id) {
        task_t *par = task_by_pid(t->parent_pid);
        if (par)
            par->children_cpu_ticks += t->cpu_ticks;
    }
    /* Children become orphans: reparent to init, idle reaps. */
    for (int i = 0; i < TASK_MAX; i++) {
        if (g_tasks[i].parent_pid == t->id && g_tasks[i].id != t->id) {
            g_tasks[i].parent_pid = 1;
            g_tasks[i].orphaned = 1;
        }
    }
    task_wake_all(&t->join_waiters);
    task_wake_all(&t->ipc_send_waiters); /* senders get ESRCH */
    klog(LOG_INFO, "sched", "task %s pid=%u exited code=%d sig=%u",
         t->name, (uint64_t)t->id, (int64_t)code, (uint64_t)sig);
}

void task_force_terminate(task_t *t, int sig, int code)
{
    if (t->state == TASK_ZOMBIE || t->state == TASK_REAPING ||
        t->state == TASK_FREE || t->id == 1)
        return;
    task_become_zombie(t, code, sig);
}

_Noreturn void task_exit(int code)
{
    hal_cli();
    task_t *t = g_current;
    if (t->id == 1)
        panic("INIT TASK EXITED");
    /* CLONE_CHILD_CLEARTID: zero the tid word and wake futex
     * waiters (pthread_join) before becoming a zombie. */
    if (t->is_user && t->clear_tid_addr) {
        uint32_t zero = 0;
        if (process_rw_current(t->clear_tid_addr, &zero, 4, 1) == 0)
            futex_wake_process(t->proc, t->clear_tid_addr, 1);
        t->clear_tid_addr = 0;
    }
    task_become_zombie(t, code, t->exit_signal);
    schedule(); /* zombie never resumes */
    panic("ZOMBIE RESUMED");
}

static void task_reap(task_t *t)
{
    /* User tasks: the shared fd table closes in process_reap
     * when the last thread of the process is reaped (M13).
     * Kernel tasks own their table directly. */
    if (!t->is_user)
        fd_close_all(t);
    if (t->is_user)
        process_reap(t);
    if (t->kstack_va) {
        for (uint32_t i = 0; i < KSTACK_PAGES; i++) {
            uint64_t va = t->kstack_va + PAGE + i * PAGE;
            uint64_t pa = 0;
            if (kernel_unmap(va, &pa) == 0) {
                hal_invlpg(va);
                frame_free(pa);
            }
        }
    }
    int id = t->id;
    task_clear(t);
    (void)id;
}

int task_wait(int pid, int *exit_code_out)
{
    for (;;) {
        uint64_t flags = hal_read_rflags();
        hal_cli();
        task_t *t = task_by_pid(pid);
        if (!t || t == g_current) {
            if (flags & (1ULL << 9))
                hal_sti();
            return -1;
        }
        if (t->state == TASK_REAPING) {
            if (flags & (1ULL << 9))
                hal_sti();
            return -1; /* another waiter claimed the reap */
        }
        if (t->state == TASK_ZOMBIE) {
            t->state = TASK_REAPING; /* claim under cli */
            if (exit_code_out)
                *exit_code_out = t->exit_code;
            if (flags & (1ULL << 9))
                hal_sti();
            task_reap(t);
            return 0;
        }
        /* Park on the target's join queue (single-linked via
         * wait_next; wake_all in task_exit). */
        g_current->wait_next = t->join_waiters;
        t->join_waiters = g_current;
        g_current->state = TASK_BLOCKED;
        schedule();
        if (flags & (1ULL << 9))
            hal_sti();
    }
}

int task_wait_nohang(int pid, int *exit_code_out)
{
    return task_wait_nohang_ex(pid, exit_code_out, NULL);
}

int task_wait_nohang_ex(int pid, int *exit_code_out, int *signal_out)
{
    uint64_t flags = hal_read_rflags();
    hal_cli();
    task_t *t = task_by_pid(pid);
    if (!t || t == g_current || t->state == TASK_REAPING) {
        if (flags & (1ULL << 9))
            hal_sti();
        return -1;
    }
    if (t->state != TASK_ZOMBIE) {
        if (flags & (1ULL << 9))
            hal_sti();
        return 0;
    }
    t->state = TASK_REAPING;
    if (exit_code_out)
        *exit_code_out = t->exit_code;
    if (signal_out)
        *signal_out = t->exit_signal;
    if (flags & (1ULL << 9))
        hal_sti();
    task_reap(t);
    return 1;
}

int sched_snapshot(tushi_proc_info_t *out, int max)
{
    int n = 0;
    uint64_t flags = hal_read_rflags();
    hal_cli();
    for (int i = 0; i < TASK_MAX && n < max; i++) {
        task_t *t = &g_tasks[i];
        if (t->state == TASK_FREE)
            continue;
        tushi_proc_info_t *e = &out[n++];
        memset(e, 0, sizeof(*e));
        e->pid = t->id;
        e->parent_pid = t->parent_pid;
        e->state = (uint32_t)t->state;
        e->is_user = (uint32_t)t->is_user;
        e->personality = (uint32_t)t->personality;
        e->uid = (uint32_t)t->uid;
        e->gid = (uint32_t)t->gid;
        e->caps = t->caps;
        e->flags = (t->session_leader
                        ? TUSHI_PROC_FLAG_SESSION_LEADER : 0u) |
                   (t->orphaned ? TUSHI_PROC_FLAG_ORPHANED : 0u);
        e->cpu_ticks = t->cpu_ticks;
        e->syscall_count = t->syscall_count;
        for (int j = 0; j < TASK_NAME_MAX - 1 && t->name[j]; j++)
            e->name[j] = t->name[j];
    }
    if (flags & (1ULL << 9))
        hal_sti();
    return n;
}

int task_wait_child_peek(int parent_pid, int sel_kind, int sel_id,
                         int want, wait_event_t *ev)
{
    int found = 0;
    wait_event_t stop_ev, cont_ev;
    int have_stop = 0, have_cont = 0;
    uint64_t flags = hal_read_rflags();
    hal_cli();
    for (int i = 0; i < TASK_MAX; i++) {
        task_t *t = &g_tasks[i];
        if (t->state == TASK_FREE || t->parent_pid != parent_pid ||
            t->is_thread)
            continue; /* threads are not wait4 children */
        if (sel_kind == WAIT_SEL_PID && t->id != sel_id)
            continue;
        if (sel_kind == WAIT_SEL_PGID && t->pgid != sel_id)
            continue;
        found = 1;
        if ((want & WAIT_WANT_EXIT) && t->state == TASK_ZOMBIE) {
            t->state = TASK_REAPING; /* claim under cli */
            ev->child_pid = t->id;
            ev->kind = WAIT_EV_EXIT;
            ev->code = t->exit_code;
            ev->signal = t->exit_signal;
            ev->uid = t->uid;
            ev->seq = t->job_seq;
            if (flags & (1ULL << 9))
                hal_sti();
            return 1;
        }
        if ((want & WAIT_WANT_STOP) && t->stopped &&
            !t->stop_reported && !have_stop) {
            have_stop = 1;
            stop_ev.child_pid = t->id;
            stop_ev.kind = WAIT_EV_STOP;
            stop_ev.code = 0;
            stop_ev.signal = t->stop_signal;
            stop_ev.uid = t->uid;
            stop_ev.seq = t->job_seq;
        }
        if ((want & WAIT_WANT_CONT) && !t->stopped &&
            t->cont_pending && !have_cont) {
            have_cont = 1;
            cont_ev.child_pid = t->id;
            cont_ev.kind = WAIT_EV_CONT;
            cont_ev.code = 0;
            cont_ev.signal = 18; /* SIGCONT */
            cont_ev.uid = t->uid;
            cont_ev.seq = t->job_seq;
        }
    }
    if (flags & (1ULL << 9))
        hal_sti();
    /* Priority: exit (above) > stopped > continued. */
    if (have_stop) {
        *ev = stop_ev;
        return 1;
    }
    if (have_cont) {
        *ev = cont_ev;
        return 1;
    }
    return found ? 0 : -1;
}

int task_wait_child_commit(const wait_event_t *ev)
{
    if (ev->kind == WAIT_EV_EXIT) {
        task_t *t = task_by_pid(ev->child_pid);
        if (!t || t->state != TASK_REAPING)
            return -1;
        task_reap(t);
        return 0;
    }
    uint64_t flags = hal_read_rflags();
    hal_cli();
    task_t *t = task_by_pid(ev->child_pid);
    int ok = t && t->job_seq == ev->seq &&
             ((ev->kind == WAIT_EV_STOP && t->stopped &&
               !t->stop_reported) ||
              (ev->kind == WAIT_EV_CONT && !t->stopped &&
               t->cont_pending));
    if (ok) {
        if (ev->kind == WAIT_EV_STOP)
            t->stop_reported = 1;
        else
            t->cont_pending = 0;
    }
    if (flags & (1ULL << 9))
        hal_sti();
    return ok ? 0 : -1;
}

void task_wait_child_abort(const wait_event_t *ev)
{
    if (ev->kind != WAIT_EV_EXIT)
        return; /* stop/cont peek consumed nothing */
    task_wait_child_unclaim(ev->child_pid);
}

int task_wait_child_claim(int parent_pid, int pid, int *child_pid,
                          int *code_out, int *signal_out,
                          int *uid_out)
{
    wait_event_t ev;
    int rc = task_wait_child_peek(
        parent_pid, pid > 0 ? WAIT_SEL_PID : WAIT_SEL_ANY, pid,
        WAIT_WANT_EXIT, &ev);
    if (rc == 1) {
        *child_pid = ev.child_pid;
        if (code_out)
            *code_out = ev.code;
        if (signal_out)
            *signal_out = ev.signal;
        if (uid_out)
            *uid_out = ev.uid;
    }
    return rc;
}

void task_wait_child_unclaim(int child_pid)
{
    uint64_t flags = hal_read_rflags();
    hal_cli();
    task_t *t = task_by_pid(child_pid);
    if (t && t->state == TASK_REAPING)
        t->state = TASK_ZOMBIE; /* waitable again, status kept */
    if (flags & (1ULL << 9))
        hal_sti();
}

void task_wait_child_finish(int child_pid)
{
    task_t *t = task_by_pid(child_pid);
    if (t && t->state == TASK_REAPING)
        task_reap(t);
}

int task_wait_child(int parent_pid, int pid, int *child_pid,
                    int *code_out, int *signal_out)
{
    int rc = task_wait_child_claim(parent_pid, pid, child_pid,
                                   code_out, signal_out, NULL);
    if (rc == 1)
        task_wait_child_finish(*child_pid);
    return rc;
}
