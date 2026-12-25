/* M3 self-tests, run by the init task after the M2 checks.
 * Every check panics on failure; markers are emitted exactly once
 * and asserted by tests/boot_test.py. */
#include <stddef.h>
#include "kernel.h"
#include "sched.h"
#include "process.h"
#include "syscall.h"
#include "log.h"
#include "serial.h"
#include "pit.h"
#include "testprog.h"
#include "testprog_elf.h"

#define CHECK(cond, msg) do { if (!(cond)) panic(msg); } while (0)

/* ---------- scheduler: yield alternation + preemption ---------- */

static char g_seq[64];
static volatile int g_seq_len;
static mutex_t g_seq_mutex;

static void seq_thread(void *arg)
{
    char c = (char)(uint64_t)arg;
    for (int i = 0; i < 10; i++) {
        mutex_lock(&g_seq_mutex);
        g_seq[g_seq_len++] = c;
        mutex_unlock(&g_seq_mutex);
        task_yield();
    }
}

static volatile uint64_t g_counter_a, g_counter_b;
static volatile int g_stop;

static void busy_thread(void *arg)
{
    volatile uint64_t *counter = arg;
    while (!g_stop)
        (*counter)++;
}

static void test_scheduler(void)
{
    mutex_init(&g_seq_mutex);
    g_seq_len = 0;
    int a = task_create_kernel("seq-a", seq_thread, (void *)(uint64_t)'A',
                               PRIO_NORMAL);
    int b = task_create_kernel("seq-b", seq_thread, (void *)(uint64_t)'B',
                               PRIO_NORMAL);
    CHECK(a > 0 && b > 0, "SEQ THREAD CREATE FAILED");
    int code;
    CHECK(task_wait(a, &code) == 0 && code == 0, "SEQ A WAIT FAILED");
    CHECK(task_wait(b, &code) == 0 && code == 0, "SEQ B WAIT FAILED");
    CHECK(g_seq_len == 20, "SEQ LENGTH WRONG");
    int na = 0, nb = 0, alternations = 0;
    for (int i = 0; i < g_seq_len; i++) {
        if (g_seq[i] == 'A')
            na++;
        else if (g_seq[i] == 'B')
            nb++;
        if (i && g_seq[i] != g_seq[i - 1])
            alternations++;
    }
    CHECK(na == 10 && nb == 10, "SEQ COUNTS WRONG");
    CHECK(alternations >= 10, "THREADS DID NOT ALTERNATE");

    /* Preemption: two busy threads that never yield must both make
     * progress while init sleeps — only the timer can switch. */
    g_counter_a = g_counter_b = 0;
    g_stop = 0;
    a = task_create_kernel("busy-a", busy_thread,
                           (void *)&g_counter_a, PRIO_NORMAL);
    b = task_create_kernel("busy-b", busy_thread,
                           (void *)&g_counter_b, PRIO_NORMAL);
    task_sleep(60); /* 600 ms */
    uint64_t ca = g_counter_a, cb = g_counter_b;
    g_stop = 1;
    CHECK(task_wait(a, &code) == 0, "BUSY A WAIT FAILED");
    CHECK(task_wait(b, &code) == 0, "BUSY B WAIT FAILED");
    klog(LOG_INFO, "m3", "preempt counters a=%u b=%u", ca, cb);
    CHECK(ca > 10000 && cb > 10000, "PREEMPTION DID NOT SHARE CPU");
    uint64_t hi = ca > cb ? ca : cb, lo = ca > cb ? cb : ca;
    CHECK(hi < lo * 4, "PREEMPTION UNFAIR");

    /* Priority: a high-priority busy thread starves a normal one. */
    g_counter_a = g_counter_b = 0;
    g_stop = 0;
    task_set_priority(task_current(), PRIO_HIGH);
    a = task_create_kernel("prio-hi", busy_thread,
                           (void *)&g_counter_a, PRIO_HIGH);
    b = task_create_kernel("prio-lo", busy_thread,
                           (void *)&g_counter_b, PRIO_NORMAL);
    task_sleep(40);
    ca = g_counter_a;
    cb = g_counter_b;
    g_stop = 1;
    CHECK(task_wait(a, &code) == 0, "PRIO HI WAIT FAILED");
    CHECK(task_wait(b, &code) == 0, "PRIO LO WAIT FAILED");
    task_set_priority(task_current(), PRIO_NORMAL);
    klog(LOG_INFO, "m3", "priority counters hi=%u lo=%u", ca, cb);
    CHECK(ca > 10000, "HIGH PRIO DID NOT RUN");
    CHECK(cb * 10 < ca, "LOW PRIO NOT STARVED BY HIGH");

    /* Sleep: a sleeping thread wakes after its ticks, not before. */
    uint64_t t0 = pit_ticks();
    task_sleep(20);
    uint64_t elapsed = pit_ticks() - t0;
    CHECK(elapsed >= 20 && elapsed < 60, "SLEEP TICKS WRONG");
    serial_puts("SCHED-OK\n");
}

/* ---------- mutex / semaphore ---------- */

static mutex_t g_counter_mutex;
static volatile uint64_t g_shared;
#define MUTEX_THREADS 4
#define MUTEX_ITERS 25000

static void mutex_thread(void *arg)
{
    (void)arg;
    for (int i = 0; i < MUTEX_ITERS; i++) {
        mutex_lock(&g_counter_mutex);
        g_shared++;
        mutex_unlock(&g_counter_mutex);
        if ((i & 0x3ff) == 0)
            task_yield();
    }
}

static volatile uint64_t g_racy;
static void racy_thread(void *arg)
{
    (void)arg;
    for (int i = 0; i < 1000; i++) {
        uint64_t v = g_racy;
        task_yield(); /* deterministic lost update without a lock */
        g_racy = v + 1;
    }
}

static sem_t g_sem;
static volatile uint64_t g_sem_count;
static void sem_producer(void *arg)
{
    (void)arg;
    for (int i = 0; i < 500; i++)
        sem_post(&g_sem);
}
static void sem_consumer(void *arg)
{
    (void)arg;
    for (int i = 0; i < 500; i++) {
        sem_wait(&g_sem);
        g_sem_count++;
    }
}

static sem_t g_sem_a, g_sem_b;
static volatile int g_pingpong;
static void sem_ping(void *arg)
{
    (void)arg;
    for (int i = 0; i < 200; i++) {
        sem_wait(&g_sem_a);
        g_pingpong++;
        sem_post(&g_sem_b);
    }
}
static void sem_pong(void *arg)
{
    (void)arg;
    for (int i = 0; i < 200; i++) {
        sem_wait(&g_sem_b);
        g_pingpong++;
        sem_post(&g_sem_a);
    }
}

static void test_sync(void)
{
    mutex_init(&g_counter_mutex);
    g_shared = 0;
    int pids[MUTEX_THREADS];
    for (int i = 0; i < MUTEX_THREADS; i++)
        pids[i] = task_create_kernel("mutex", mutex_thread, NULL,
                                     PRIO_NORMAL);
    int code;
    for (int i = 0; i < MUTEX_THREADS; i++)
        CHECK(task_wait(pids[i], &code) == 0, "MUTEX WAIT FAILED");
    klog(LOG_INFO, "m3", "mutex counter=%u expected=%u", g_shared,
         (uint64_t)(MUTEX_THREADS * MUTEX_ITERS));
    CHECK(g_shared == MUTEX_THREADS * MUTEX_ITERS,
          "MUTEX COUNTER NOT EXACT");
    serial_puts("MUTEX-OK\n");

    g_racy = 0;
    int r1 = task_create_kernel("racy1", racy_thread, NULL, PRIO_NORMAL);
    int r2 = task_create_kernel("racy2", racy_thread, NULL, PRIO_NORMAL);
    CHECK(task_wait(r1, &code) == 0 && task_wait(r2, &code) == 0,
          "RACY WAIT FAILED");
    klog(LOG_INFO, "m3", "racy counter=%u of 2000 (lost updates expected)",
         g_racy);
    CHECK(g_racy < 2000, "RACY COUNTER DID NOT LOSE UPDATES");

    sem_init(&g_sem, 0);
    g_sem_count = 0;
    int cons = task_create_kernel("sem-cons", sem_consumer, NULL,
                                  PRIO_NORMAL);
    int prod = task_create_kernel("sem-prod", sem_producer, NULL,
                                  PRIO_NORMAL);
    CHECK(task_wait(cons, &code) == 0 && task_wait(prod, &code) == 0,
          "SEM WAIT FAILED");
    CHECK(g_sem_count == 500, "SEMAPHORE COUNT WRONG");

    /* Ping-pong: 200 exchanges, each side blocks every round. */
    sem_init(&g_sem_a, 1);
    sem_init(&g_sem_b, 0);
    g_pingpong = 0;
    int pa = task_create_kernel("sem-a", sem_ping, NULL, PRIO_NORMAL);
    int pb = task_create_kernel("sem-b", sem_pong, NULL, PRIO_NORMAL);
    CHECK(task_wait(pa, &code) == 0 && task_wait(pb, &code) == 0,
          "SEM PINGPONG WAIT FAILED");
    CHECK(g_pingpong == 400, "SEM PINGPONG COUNT WRONG");
    serial_puts("SEM-OK\n");
}

/* ---------- user processes ---------- */

static int spawn_user(uint64_t mode, uint64_t param, const char *name)
{
    int pid = process_create(testprog_elf, testprog_elf_len,
                             mode | (param << 8), name);
    CHECK(pid > 0, "USER PROCESS CREATE FAILED");
    return pid;
}

static void test_user(void)
{
    uint64_t free_before = frames_free_count();
    int pid = spawn_user(TP_HELLO, 0, "hello");
    int code;
    CHECK(task_wait(pid, &code) == 0, "HELLO WAIT FAILED");
    CHECK(code == 42, "HELLO EXIT CODE WRONG");
    serial_puts("USER-OK\n");
    uint64_t free_after = frames_free_count();
    klog(LOG_INFO, "m3", "frames before=%u after=%u",
         free_before, free_after);
    CHECK(free_after == free_before, "PROCESS FRAMES LEAKED");
    serial_puts("EXIT-OK\n");

    /* Hostile syscall arguments: errors, process survives. */
    pid = spawn_user(TP_HOSTILE, 0, "hostile");
    CHECK(task_wait(pid, &code) == 0 && code == 0, "HOSTILE FAILED");
    serial_puts("SYSCALL-OK\n");

    /* IPC ping-pong, 100 round trips with payload verification. */
    int pong = spawn_user(TP_IPC_PONG, 0, "pong");
    int ping = spawn_user(TP_IPC_PING, (uint64_t)pong, "ping");
    CHECK(task_wait(ping, &code) == 0 && code == 0, "PING FAILED");
    CHECK(task_wait(pong, &code) == 0 && code == 0, "PONG FAILED");
    serial_puts("IPC-OK\n");

    /* Same VA, different data: address-space isolation. */
    int d1 = spawn_user(TP_DATA, 0x11, "data1");
    int d2 = spawn_user(TP_DATA, 0x77, "data2");
    CHECK(task_wait(d1, &code) == 0 && code == 0, "DATA1 FAILED");
    CHECK(task_wait(d2, &code) == 0 && code == 0, "DATA2 FAILED");

    /* User faults terminate only the faulting process. */
    static const struct { uint64_t mode; int code; const char *name; }
    faults[] = {
        {TP_FAULT_KERNEL, 114, "fault-kernel"},
        {TP_FAULT_UNMAPPED, 114, "fault-unmapped"},
        {TP_FAULT_DIV0, 100, "fault-div0"},
        {TP_FAULT_NX, 114, "fault-nx"},
    };
    uint64_t free_pre_fault = frames_free_count();
    for (uint64_t i = 0; i < sizeof(faults) / sizeof(faults[0]); i++) {
        int fp = spawn_user(faults[i].mode, 0, faults[i].name);
        CHECK(task_wait(fp, &code) == 0, "FAULT WAIT FAILED");
        CHECK(code == faults[i].code, "FAULT EXIT CODE WRONG");
    }
    CHECK(frames_free_count() == free_pre_fault,
          "FAULT PROCESS FRAMES LEAKED");
    /* Kernel and a fresh process still work after the faults. */
    pid = spawn_user(TP_HELLO, 0, "hello2");
    CHECK(task_wait(pid, &code) == 0 && code == 42,
          "POST-FAULT PROCESS FAILED");
    serial_puts("ISOLATION-OK\n");
}

/* ---------- adversarial-review regressions ---------- */

static volatile int g_wait_results[2];
static volatile int g_wait_target;
static void double_waiter(void *arg)
{
    int code;
    g_wait_results[(uint64_t)arg] = task_wait(g_wait_target, &code);
}

static void test_review_regressions(void)
{
    int code;

    /* ELF with a memsz=0 segment pointing into the kernel half
     * must not map anything (review finding 1). */
    static uint8_t evil_elf[64 + 56];
    memset(evil_elf, 0, sizeof(evil_elf));
    evil_elf[0] = 0x7f; evil_elf[1] = 'E'; evil_elf[2] = 'L';
    evil_elf[3] = 'F'; evil_elf[4] = 2; evil_elf[5] = 1;
    *(uint16_t *)(evil_elf + 16) = 2;        /* ET_EXEC */
    *(uint16_t *)(evil_elf + 18) = 0x3e;     /* x86-64 */
    *(uint64_t *)(evil_elf + 24) = 0x400000; /* entry */
    *(uint64_t *)(evil_elf + 32) = 64;       /* phoff */
    *(uint16_t *)(evil_elf + 54) = 56;       /* phentsize */
    *(uint16_t *)(evil_elf + 56) = 1;        /* phnum */
    uint8_t *ph = evil_elf + 64;
    *(uint32_t *)(ph + 0) = 1;               /* PT_LOAD */
    *(uint32_t *)(ph + 4) = 6;               /* RW */
    *(uint64_t *)(ph + 16) = 0xFFFFB00010000001ULL; /* kernel VA+1 */
    *(uint64_t *)(ph + 32) = 0;              /* filesz */
    *(uint64_t *)(ph + 40) = 0;              /* memsz */
    uint64_t free_before = frames_free_count();
    int rc = process_create(evil_elf, sizeof(evil_elf), 0, "evil");
    CHECK(rc < 0, "MEMSZ0 ELF ACCEPTED");
    CHECK(frames_free_count() == free_before, "MEMSZ0 ELF MAPPED PAGES");

    /* IPC sender blocked on a full mailbox whose recipient exits
     * must wake with ESRCH, not hang (review finding 2). */
    int sleeper = spawn_user(TP_SLEEP_EXIT, 0, "ipc-target");
    int filler = spawn_user(TP_IPC_FILL, (uint64_t)sleeper, "ipc-fill");
    CHECK(task_wait(filler, &code) == 0 && code == 0,
          "IPC FILL SENDER DID NOT GET ESRCH");
    CHECK(task_wait(sleeper, &code) == 0 && code == 7,
          "IPC TARGET EXIT WRONG");

    /* Two waiters on one pid: exactly one reaps (finding 3). */
    int hello = spawn_user(TP_HELLO, 0, "double-wait");
    g_wait_target = hello;
    g_wait_results[0] = g_wait_results[1] = 99;
    int w1 = task_create_kernel("waiter1", double_waiter,
                                (void *)(uint64_t)0, PRIO_NORMAL);
    int w2 = task_create_kernel("waiter2", double_waiter,
                                (void *)(uint64_t)1, PRIO_NORMAL);
    CHECK(task_wait(w1, &code) == 0 && task_wait(w2, &code) == 0,
          "DOUBLE WAITERS FAILED");
    CHECK((g_wait_results[0] == 0) != (g_wait_results[1] == 0),
          "DOUBLE WAIT BOTH REAPED OR NEITHER");

    /* XMM state preserved per process across sleeps (finding 4). */
    int f1 = spawn_user(TP_FPU, 1, "fpu1");
    int f2 = spawn_user(TP_FPU, 2, "fpu2");
    CHECK(task_wait(f1, &code) == 0 && code == 0, "FPU1 FAILED");
    CHECK(task_wait(f2, &code) == 0 && code == 0, "FPU2 FAILED");
    serial_puts("REVIEW-M3-OK\n");
}

void m3_selftest(void)
{
    test_scheduler();
    test_sync();
    test_user();
    test_review_regressions();
    serial_puts("TUSHI-NEXT-M3-OK\n");
}
