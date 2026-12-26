/* linux-m12: named Linux-ABI app proving the M12 Linux
 * Foundation surface — execve (argv/envp/fd/CLOEXEC/handler
 * reset/rollback/dynamic interp/de-exec threads), cwd/dirfd,
 * rename/truncate/fsync/umask/statx/readlink/waitid/prctl,
 * madvise/mremap, signals (INT/TERM/CHLD/ABRT/sigsuspend),
 * multithread futex mutex+barrier exact counter.
 * Exit 13 on full success; M12-FAIL <n> + exit n otherwise.
 * Modes (argv[1]): exec-target, exec-thread-target. */
#include "linux_sys.h"

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void put(const char *s) { lx_write(1, s, (lx_ulong)slen(s)); }
static int seq(const char *a, const char *b)
{
    int i = 0;
    while (a[i] && a[i] == b[i]) i++;
    return a[i] == b[i];
}
static void fail(int n)
{
    char buf[16] = "M12-FAIL ";
    int i = 9;
    if (n >= 100) buf[i++] = (char)('0' + n / 100);
    if (n >= 10) buf[i++] = (char)('0' + (n / 10) % 10);
    buf[i++] = (char)('0' + n % 10);
    buf[i++] = '\n';
    lx_write(1, buf, (lx_ulong)i);
    lx_exit_group(n);
}
#define CHECK(cond, n) do { if (!(cond)) fail(n); } while (0)
static long S(long n, long a, long b, long c)
{ return lx_sys6(n, a, b, c, 0, 0, 0); }
static long S6(long n, long a, long b, long c, long d, long e, long f)
{ return lx_sys6(n, a, b, c, d, e, f); }
static int atoi_(const char *s)
{
    int v = 0;
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return v;
}
static int wait_code(long pid)
{
    int st = 0;
    long r;
    do {
        r = S6(LX_SYS_WAIT4, pid, (long)&st, 0, 0, 0, 0);
    } while (r == -LX_EINTR); /* SIGCHLD handler installed */
    if (r != pid)
        return -1;
    if ((st & 0x7f) != 0)
        return -2;
    return (st >> 8) & 0xff;
}
static void install(int sig, void *handler)
{
    struct lx_sigaction sa;
    for (int i = 0; i < (int)sizeof(sa); i++) ((char *)&sa)[i] = 0;
    sa.handler = handler;
    if (S6(LX_SYS_RT_SIGACTION, sig, (long)&sa, 0, 8, 0, 0) != 0)
        fail(200);
}
static volatile int g_int, g_term, g_chld, g_abrt, g_usr1;
static void h_int(int s) { (void)s; g_int++; }
static void h_term(int s) { (void)s; g_term++; }
static void h_chld(int s) { (void)s; g_chld++; }
static void h_abrt(int s) { (void)s; g_abrt++; }
static void h_usr1(int s) { (void)s; g_usr1++; }

/* clone thread trampoline (same pattern as linux-posix) */
__asm__(
    ".globl m12_clone_thread\n"
    "m12_clone_thread:\n"
    "  push %rbx\n  push %r12\n  push %r13\n  push %r14\n  push %r15\n"
    "  mov %rdi, %r12\n"
    "  mov %rsi, %r13\n"
    "  mov %rdx, %rsi\n"
    "  mov %rcx, %rdi\n"
    "  mov %r8, %rdx\n"
    "  mov %r9, %r10\n"
    "  mov 48(%rsp), %r8\n"
    "  xor %r9d, %r9d\n"
    "  mov $56, %eax\n  syscall\n"
    "  test %rax, %rax\n  jnz m12_clone_parent\n"
    "  mov %r13, %rdi\n  call *%r12\n"
    "  mov %rax, %rdi\n  mov $60, %eax\n  syscall\n"
    "  hlt\n"
    "m12_clone_parent: pop %r15\n  pop %r14\n  pop %r13\n"
    "  pop %r12\n  pop %rbx\n  ret\n");
extern long m12_clone_thread(void *fn, void *arg, void *stack_top,
                             unsigned long flags, int *ptid, int *ctid,
                             void *tls);
#define THREAD_FLAGS (LX_CLONE_VM | LX_CLONE_FS | LX_CLONE_SIGHAND | \
                      LX_CLONE_THREAD | LX_CLONE_PARENT_SETTID | \
                      LX_CLONE_CHILD_SETTID | LX_CLONE_CHILD_CLEARTID)

/* futex mutex + barrier for the multithread counter */
static volatile int g_mutex, g_counter, g_barrier_gen, g_barrier_n;
static void mutex_lock(void)
{
    for (;;) {
        int expected = 0;
        if (__atomic_compare_exchange_n(&g_mutex, &expected, 1, 0,
                                        __ATOMIC_ACQUIRE,
                                        __ATOMIC_RELAXED))
            return;
        S6(LX_SYS_FUTEX, (long)&g_mutex,
           LX_FUTEX_WAIT | LX_FUTEX_PRIVATE, 1, 0, 0, 0);
    }
}
static void mutex_unlock(void)
{
    __atomic_store_n(&g_mutex, 0, __ATOMIC_RELEASE);
    S6(LX_SYS_FUTEX, (long)&g_mutex,
       LX_FUTEX_WAKE | LX_FUTEX_PRIVATE, 1, 0, 0, 0);
}
static void barrier(int total)
{
    int gen = __atomic_load_n(&g_barrier_gen, __ATOMIC_ACQUIRE);
    if (__atomic_add_fetch(&g_barrier_n, 1, __ATOMIC_ACQ_REL) ==
        total) {
        __atomic_store_n(&g_barrier_n, 0, __ATOMIC_RELEASE);
        __atomic_add_fetch(&g_barrier_gen, 1, __ATOMIC_ACQ_REL);
        S6(LX_SYS_FUTEX, (long)&g_barrier_gen,
           LX_FUTEX_WAKE | LX_FUTEX_PRIVATE, total, 0, 0, 0);
    } else {
        while (__atomic_load_n(&g_barrier_gen, __ATOMIC_ACQUIRE) ==
               gen)
            S6(LX_SYS_FUTEX, (long)&g_barrier_gen,
               LX_FUTEX_WAIT | LX_FUTEX_PRIVATE, gen, 0, 0, 0);
    }
}
#define NTHREADS 4
#define PER_THREAD 5000
static long counter_fn(void *arg)
{
    (void)arg;
    barrier(NTHREADS);
    for (int i = 0; i < PER_THREAD; i++) {
        mutex_lock();
        g_counter++;
        mutex_unlock();
    }
    barrier(NTHREADS);
    return 0;
}
static long sleeper_fn(void *arg)
{
    (void)arg;
    for (;;) {
        struct lx_timespec ts = {5, 0};
        S(LX_SYS_NANOSLEEP, (long)&ts, 0, 0);
    }
    return 0;
}

/* Review H3: a non-leader thread looping execve must get
 * ENOSYS immediately (never park on the staging mutex), and a
 * thread hammering clone must get EAGAIN while the leader's
 * exec is in flight, never create a thread into the image
 * being replaced. */
static volatile int g_exec_loop_bad, g_clone_eagain, g_clone_ok;
static long exec_loop_fn(void *arg)
{
    (void)arg;
    char *argv[] = {(char *)"linux-m12",
                    (char *)"exec-loop-target", 0};
    char *envp[] = {0};
    for (;;) {
        long r = S6(LX_SYS_EXECVE, (long)"/bin/linux-m12",
                    (long)argv, (long)envp, 0, 0, 0);
        if (r != -LX_ENOSYS)
            g_exec_loop_bad = 1;
        S(24, 0, 0, 0); /* sched_yield */
    }
    return 0;
}
static long exit_fn(void *arg) { (void)arg; return 0; }
static long clone_hammer_fn(void *arg)
{
    (void)arg;
    void *stack = (void *)lx_mmap(0, 65536,
                                  LX_PROT_READ | LX_PROT_WRITE,
                                  LX_MAP_PRIVATE |
                                      LX_MAP_ANONYMOUS,
                                  -1, 0);
    if ((long)stack <= 0)
        return 1;
    for (;;) {
        int ptid = 0, ctid = 0;
        long tid = m12_clone_thread((void *)exit_fn, 0,
                                    (char *)stack + 65536,
                                    THREAD_FLAGS, &ptid, &ctid, 0);
        if (tid > 0) {
            g_clone_ok++;
            int spins = 0;
            while (ctid != 0 && spins < 500) {
                struct lx_timespec to = {0, 10 * 1000 * 1000};
                S6(LX_SYS_FUTEX, (long)&ctid,
                   LX_FUTEX_WAIT | LX_FUTEX_PRIVATE, ctid,
                   (long)&to, 0, 0);
                spins++;
            }
        } else if (tid == -LX_EAGAIN) {
            g_clone_eagain++;
            S(24, 0, 0, 0);
        } else {
            S(24, 0, 0, 0);
        }
    }
    return 0;
}
static volatile int g_alive_counter;
static long alive_fn(void *arg)
{
    (void)arg;
    for (;;) {
        struct lx_timespec ts = {0, 10 * 1000 * 1000};
        S(LX_SYS_NANOSLEEP, (long)&ts, 0, 0);
        g_alive_counter++;
    }
    return 0;
}

long m12_chdir_thread(void *arg)
{
    (void)arg;
    if (S(LX_SYS_CHDIR, (long)"/home/m12dir", 0, 0) != 0)
        return 1;
    S(LX_SYS_UMASK, 027, 0, 0);
    return 0;
}

static int exec_target(int argc, char **argv, char **envp)
{
    /* argv: prog exec-target <keepfd> <cloexecfd> */
    CHECK(argc == 4, 101);
    CHECK(seq(argv[1], "exec-target"), 102);
    int env_ok = 0;
    for (int i = 0; envp[i]; i++)
        if (seq(envp[i], "M12_ENV=present"))
            env_ok = 1;
    CHECK(env_ok, 103);
    int keepfd = atoi_(argv[2]);
    int cloexecfd = atoi_(argv[3]);
    char buf[8];
    /* inherited fd, shared offset: parent read 4, we read next 4 */
    CHECK(lx_read(keepfd, buf, 4) == 4, 104);
    CHECK(buf[0] != 'B', 105); /* not the start of the motd */
    /* CLOEXEC fd is closed */
    CHECK(lx_read(cloexecfd, buf, 1) == -LX_EBADF, 106);
    /* handler reset: SIGUSR1 caught -> DFL, SIGUSR2 IGN kept */
    struct lx_sigaction old;
    for (int i = 0; i < (int)sizeof(old); i++) ((char *)&old)[i] = 0;
    CHECK(S6(LX_SYS_RT_SIGACTION, LX_SIGUSR1, 0, (long)&old, 8, 0,
             0) == 0, 107);
    CHECK(old.handler == LX_SIG_DFL, 108);
    CHECK(S6(LX_SYS_RT_SIGACTION, LX_SIGUSR2, 0, (long)&old, 8, 0,
             0) == 0, 109);
    CHECK(old.handler == LX_SIG_IGN, 110);
    /* blocked mask preserved: SIGUSR1 was blocked pre-exec */
    unsigned long mask = 0;
    CHECK(S6(LX_SYS_RT_SIGPROCMASK, LX_SIG_BLOCK, 0, (long)&mask, 8,
             0, 0) == 0, 111);
    CHECK(mask & (1UL << (LX_SIGUSR1 - 1)), 112);
    put("M12-EXEC-TARGET-OK\n");
    return 43;
}

int m12_main(long *sp)
{
    long argc = sp[0];
    char **argv = (char **)(sp + 1);
    char **envp = argv + argc + 1;
    if (argc >= 2 && seq(argv[1], "exec-target"))
        return exec_target((int)argc, argv, envp);
    if (argc >= 2 && seq(argv[1], "exec-thread-target")) {
        put("M12-EXEC-THREAD-OK\n");
        return 44;
    }
    if (argc >= 2 && seq(argv[1], "exec-loop-target"))
        return 46; /* a non-leader exec succeeded: H3 regression */
    if (argc >= 2 && seq(argv[1], "nnp-target")) {
        /* NO_NEW_PRIVS survives exec and reads back true */
        if (S(LX_SYS_PRCTL, 39, 0, 0) != 1)
            return 48;
        put("M12-NNP-OK\n");
        return 45;
    }
    if (argc >= 2 && seq(argv[1], "caps-exec")) {
        /* Spawned by the kernel self-test with uid 1000 + ALL
         * caps: exec must clear them, so native permtest (caps
         * == 0, disk/fb/net denied) passes in the new image. */
        S(LX_SYS_PRCTL, 38, 1, 0); /* NO_NEW_PRIVS */
        char *pargv[] = {(char *)"permtest", 0};
        char *penvp[] = {0};
        S6(LX_SYS_EXECVE, (long)"/bin/permtest", (long)pargv,
           (long)penvp, 0, 0, 0);
        return 3; /* exec returned */
    }
    long pid = lx_getpid();
    CHECK(pid > 0, 1);
    CHECK(S(LX_SYS_GETTID, 0, 0, 0) == pid, 2);
    CHECK(S(LX_SYS_GETPPID, 0, 0, 0) > 0, 3);
    CHECK(S(218, 0, 0, 0) == pid, 4); /* set_tid_address */

    /* ---------- execve failures: rollback, process alive ------ */
    char *bad_argv[] = {(char *)"x", 0};
    char *bad_envp[] = {0};
    CHECK(S6(LX_SYS_EXECVE, (long)"/bin/non-esiste", (long)bad_argv,
             (long)bad_envp, 0, 0, 0) == -LX_ENOENT, 5);
    {
        long bfd = lx_openat(LX_AT_FDCWD, "/home/badexec",
                             LX_O_WRONLY | LX_O_CREAT | LX_O_TRUNC,
                             0755);
        CHECK(bfd >= 0, 6);
        lx_write(bfd, "not an elf", 10);
        lx_close((int)bfd);
        S(LX_SYS_CHMOD, (long)"/home/badexec", 0755, 0);
    }
    CHECK(S6(LX_SYS_EXECVE, (long)"/home/badexec", (long)bad_argv,
             (long)bad_envp, 0, 0, 0) == -LX_ENOEXEC, 6);
    CHECK(S6(LX_SYS_EXECVE, (long)"/bin", (long)bad_argv,
             (long)bad_envp, 0, 0, 0) == -LX_EACCES, 7);
    CHECK(S6(LX_SYS_EXECVE, 0x1000, (long)bad_argv, (long)bad_envp,
             0, 0, 0) == -LX_EFAULT, 8);
    CHECK(S6(LX_SYS_EXECVE, (long)"/bin/linux-m12", 0x1000,
             (long)bad_envp, 0, 0, 0) == -LX_EFAULT, 9);
    long nfd = lx_openat(LX_AT_FDCWD, "/home/noexec",
                         LX_O_WRONLY | LX_O_CREAT | LX_O_TRUNC, 0600);
    CHECK(nfd >= 0, 10);
    lx_write(nfd, "x", 1);
    lx_close((int)nfd);
    CHECK(S6(LX_SYS_EXECVE, (long)"/home/noexec", (long)bad_argv,
             (long)bad_envp, 0, 0, 0) == -LX_EACCES, 11);
    put("M12-EXEC-ROLLBACK-OK\n");

    /* ---------- execve success via fork ----------------------- */
    long keepfd = lx_openat(LX_AT_FDCWD, "/etc/motd", LX_O_RDONLY, 0);
    long cloexecfd = lx_openat(LX_AT_FDCWD, "/etc/motd",
                               LX_O_RDONLY | LX_O_CLOEXEC, 0);
    CHECK(keepfd >= 3 && cloexecfd >= 3, 12);
    char b4[4];
    CHECK(lx_read(keepfd, b4, 4) == 4, 13);
    long child = S(LX_SYS_FORK, 0, 0, 0);
    CHECK(child >= 0, 14);
    if (child == 0) {
        install(LX_SIGUSR1, (void *)h_usr1);
        install(LX_SIGUSR2, LX_SIG_IGN);
        unsigned long block = 1UL << (LX_SIGUSR1 - 1);
        S6(LX_SYS_RT_SIGPROCMASK, LX_SIG_BLOCK, (long)&block, 0, 8,
           0, 0);
        char kbuf[8], cbuf[8];
        kbuf[0] = (char)('0' + keepfd);
        kbuf[1] = 0;
        cbuf[0] = (char)('0' + cloexecfd);
        cbuf[1] = 0;
        char *eargv[] = {(char *)"linux-m12", (char *)"exec-target",
                         kbuf, cbuf, 0};
        char *eenvp[] = {(char *)"M12_ENV=present", 0};
        S6(LX_SYS_EXECVE, (long)"/bin/linux-m12", (long)eargv,
           (long)eenvp, 0, 0, 0);
        lx_exit_group(3); /* exec returned: failure */
    }
    CHECK(wait_code(child) == 43, 15);
    /* dynamic ELF through execve (PT_INTERP ld-tushi) */
    child = S(LX_SYS_FORK, 0, 0, 0);
    if (child == 0) {
        char *dargv[] = {(char *)"linux-dynamic", 0};
        char *denv[] = {0};
        S6(LX_SYS_EXECVE, (long)"/bin/linux-dynamic", (long)dargv,
           (long)denv, 0, 0, 0);
        lx_exit_group(3);
    }
    CHECK(wait_code(child) == 12, 16);
    lx_close((int)keepfd);
    lx_close((int)cloexecfd);
    put("M12-EXEC-OK\n");

    /* ---------- execve with live thread (de-exec) ------------- */
    child = S(LX_SYS_FORK, 0, 0, 0);
    if (child == 0) {
        void *stack = (void *)lx_mmap(0, 65536,
                                      LX_PROT_READ | LX_PROT_WRITE,
                                      LX_MAP_PRIVATE |
                                          LX_MAP_ANONYMOUS,
                                      -1, 0);
        int ptid = 0, ctid = 0;
        long tid = m12_clone_thread((void *)sleeper_fn, 0,
                                    (char *)stack + 65536,
                                    THREAD_FLAGS, &ptid, &ctid, 0);
        if (tid <= 0)
            lx_exit_group(4);
        char *targv[] = {(char *)"linux-m12",
                         (char *)"exec-thread-target", 0};
        char *tenv[] = {0};
        S6(LX_SYS_EXECVE, (long)"/bin/linux-m12", (long)targv,
           (long)tenv, 0, 0, 0);
        lx_exit_group(5);
    }
    CHECK(wait_code(child) == 44, 17);
    put("M12-EXEC-DEEXEC-OK\n");

    /* De-exec vs sleeper + execve-loop thread + clone hammer:
     * the leader exec must still succeed (44), never EAGAIN
     * after killing some threads, never let the loop thread
     * exec (46) or a cloned thread escape into the old image. */
    child = S(LX_SYS_FORK, 0, 0, 0);
    CHECK(child >= 0, 380);
    if (child == 0) {
        void *stacks[3];
        long (*fns[3])(void *) = {sleeper_fn, exec_loop_fn,
                                  clone_hammer_fn};
        for (int i = 0; i < 3; i++) {
            stacks[i] = (void *)lx_mmap(
                0, 65536, LX_PROT_READ | LX_PROT_WRITE,
                LX_MAP_PRIVATE | LX_MAP_ANONYMOUS, -1, 0);
            int ptid = 0, ctid = 0;
            long tid = m12_clone_thread(
                (void *)fns[i], 0, (char *)stacks[i] + 65536,
                THREAD_FLAGS, &ptid, &ctid, 0);
            if (tid <= 0)
                lx_exit_group(4);
        }
        struct lx_timespec ts = {0, 100 * 1000 * 1000};
        S(LX_SYS_NANOSLEEP, (long)&ts, 0, 0);
        if (g_exec_loop_bad)
            lx_exit_group(8);
        char *targv[] = {(char *)"linux-m12",
                         (char *)"exec-thread-target", 0};
        char *tenv[] = {0};
        S6(LX_SYS_EXECVE, (long)"/bin/linux-m12", (long)targv,
           (long)tenv, 0, 0, 0);
        lx_exit_group(5); /* exec returned: de-exec failed */
    }
    CHECK(wait_code(child) == 44, 381);
    put("M12-DEEXEC-HOSTILE-OK\n");

    /* Failed exec rollback: fd offset, handler, cwd, umask and
     * a live sibling thread all intact afterwards. */
    child = S(LX_SYS_FORK, 0, 0, 0);
    CHECK(child >= 0, 382);
    if (child == 0) {
        void *stack = (void *)lx_mmap(0, 65536,
                                      LX_PROT_READ | LX_PROT_WRITE,
                                      LX_MAP_PRIVATE |
                                          LX_MAP_ANONYMOUS,
                                      -1, 0);
        int ptid = 0, ctid = 0;
        if (m12_clone_thread((void *)alive_fn, 0,
                             (char *)stack + 65536, THREAD_FLAGS,
                             &ptid, &ctid, 0) <= 0)
            lx_exit_group(4);
        long rfd = lx_openat(LX_AT_FDCWD, "/etc/motd",
                             LX_O_RDONLY, 0);
        char rb[4];
        if (rfd < 0 || lx_read(rfd, rb, 4) != 4)
            lx_exit_group(6);
        install(LX_SIGUSR1, (void *)h_usr1);
        if (S(LX_SYS_CHDIR, (long)"/home", 0, 0) != 0)
            lx_exit_group(7);
        S(LX_SYS_UMASK, 027, 0, 0);
        char *bargv[] = {(char *)"x", 0};
        char *benvp[] = {0};
        if (S6(LX_SYS_EXECVE, (long)"/bin/non-esiste",
               (long)bargv, (long)benvp, 0, 0, 0) != -LX_ENOENT)
            lx_exit_group(9);
        if (S6(LX_SYS_EXECVE, (long)"/home/badexec", (long)bargv,
               (long)benvp, 0, 0, 0) != -LX_ENOEXEC)
            lx_exit_group(10);
        if (S6(LX_SYS_LSEEK, rfd, 0, LX_SEEK_CUR, 0, 0, 0) != 4)
            lx_exit_group(11); /* fd offset intact */
        struct lx_sigaction old;
        for (int i = 0; i < (int)sizeof(old); i++)
            ((char *)&old)[i] = 0;
        if (S6(LX_SYS_RT_SIGACTION, LX_SIGUSR1, 0, (long)&old, 8,
               0, 0) != 0 ||
            old.handler != (void *)h_usr1)
            lx_exit_group(12); /* handler intact */
        char rcwd[128];
        if (S(LX_SYS_GETCWD, (long)rcwd, sizeof(rcwd), 0) <= 0 ||
            !seq(rcwd, "/home"))
            lx_exit_group(13); /* cwd intact */
        if (S(LX_SYS_UMASK, 027, 0, 0) != 027)
            lx_exit_group(14); /* umask intact */
        int before = g_alive_counter;
        struct lx_timespec ts = {0, 100 * 1000 * 1000};
        S(LX_SYS_NANOSLEEP, (long)&ts, 0, 0);
        if (g_alive_counter <= before)
            lx_exit_group(15); /* sibling thread still alive */
        lx_exit_group(47);
    }
    CHECK(wait_code(child) == 47, 383);
    put("M12-EXEC-ROLLBACK-INTACT-OK\n");

    /* NO_NEW_PRIVS: real SET/GET, irreversible, survives exec */
    child = S(LX_SYS_FORK, 0, 0, 0);
    CHECK(child >= 0, 384);
    if (child == 0) {
        if (S(LX_SYS_PRCTL, 39, 0, 0) != 0)
            lx_exit_group(6);
        if (S(LX_SYS_PRCTL, 38, 1, 0) != 0)
            lx_exit_group(7);
        if (S(LX_SYS_PRCTL, 39, 0, 0) != 1)
            lx_exit_group(8);
        if (S(LX_SYS_PRCTL, 38, 0, 0) != -LX_EINVAL)
            lx_exit_group(9); /* cannot unset */
        char *nargv[] = {(char *)"linux-m12",
                         (char *)"nnp-target", 0};
        char *nenvp[] = {0};
        S6(LX_SYS_EXECVE, (long)"/bin/linux-m12", (long)nargv,
           (long)nenvp, 0, 0, 0);
        lx_exit_group(3);
    }
    CHECK(wait_code(child) == 45, 385);

    /* ---------- cwd / dirfd / FS ------------------------------ */
    CHECK(S(LX_SYS_UMASK, 022, 0, 0) >= 0, 20);
    S(LX_SYS_UNLINK, (long)"/home/m12dir/f1", 0, 0);
    S(LX_SYS_UNLINK, (long)"/home/m12dir/f2", 0, 0);
    S(84, (long)"/home/m12dir/sub", 0, 0);
    S(84, (long)"/home/m12dir", 0, 0);
    CHECK(S(LX_SYS_MKDIR, (long)"/home/m12dir", 0755, 0) == 0, 21);
    CHECK(S(LX_SYS_MKDIR, (long)"/home/m12dir", 0755, 0) == -LX_EEXIST,
          22);
    CHECK(S(LX_SYS_CHDIR, (long)"/home/m12dir", 0, 0) == 0, 23);
    char cwd[128];
    CHECK(S(LX_SYS_GETCWD, (long)cwd, sizeof(cwd), 0) > 0, 24);
    CHECK(seq(cwd, "/home/m12dir"), 25);
    CHECK(S(LX_SYS_CHDIR, (long)"/etc/motd", 0, 0) == -LX_ENOTDIR,
          26);
    CHECK(S(LX_SYS_CHDIR, (long)"/non-esiste", 0, 0) == -LX_ENOENT,
          27);
    /* relative create with mode+umask: 0666 & ~022 = 0644 */
    long fd = lx_openat(LX_AT_FDCWD, "f1",
                        LX_O_RDWR | LX_O_CREAT | LX_O_TRUNC, 0666);
    CHECK(fd >= 0, 28);
    struct lx_stat st;
    CHECK(S(LX_SYS_FSTAT, fd, (long)&st, 0) == 0, 29);
    CHECK((st.st_mode & 0777) == 0644, 30);
    CHECK(lx_write(fd, "0123456789", 10) == 10, 31);
    /* pwrite does not move offset; pread neither */
    CHECK(S6(LX_SYS_PWRITE64, fd, (long)"AB", 2, 2, 0, 0) == 2, 32);
    CHECK(S6(LX_SYS_LSEEK, fd, 0, LX_SEEK_CUR, 0, 0, 0) == 10, 33);
    char buf[64];
    CHECK(S6(LX_SYS_PREAD64, fd, (long)buf, 10, 0, 0, 0) == 10, 34);
    CHECK(buf[2] == 'A' && buf[3] == 'B' && buf[9] == '9', 35);
    CHECK(S(LX_SYS_FSYNC, fd, 0, 0) == 0, 36);
    CHECK(S(LX_SYS_FDATASYNC, fd, 0, 0) == 0, 37);
    /* ftruncate + truncate */
    CHECK(S(LX_SYS_FTRUNCATE, fd, 4, 0) == 0, 38);
    CHECK(S(LX_SYS_FSTAT, fd, (long)&st, 0) == 0 && st.st_size == 4,
          39);
    CHECK(S(LX_SYS_TRUNCATE, (long)"f1", 12, 0) == 0, 40);
    CHECK(S(LX_SYS_STAT, (long)"./f1", (long)&st, 0) == 0 &&
              st.st_size == 12,
          41);
    lx_close((int)fd);
    /* dirfd operations */
    long dfd = lx_openat(LX_AT_FDCWD, "/home/m12dir",
                         LX_O_RDONLY | LX_O_DIRECTORY, 0);
    CHECK(dfd >= 0, 42);
    fd = lx_openat(dfd, "f1", LX_O_RDONLY, 0);
    CHECK(fd >= 0, 43);
    CHECK(lx_read(fd, buf, 4) == 4 && buf[0] == '0', 44);
    lx_close((int)fd);
    CHECK(lx_openat(dfd, "../m12dir/f1", LX_O_RDONLY, 0) >= 0, 45);
    CHECK(S6(LX_SYS_NEWFSTATAT, dfd, (long)"f1", (long)&st, 0, 0,
             0) == 0,
          46);
    CHECK(S6(262, dfd, (long)"", (long)&st, LX_AT_EMPTY_PATH, 0, 0) ==
              0 &&
              (st.st_mode & 0170000) == 0040000,
          47);
    CHECK(S6(LX_SYS_MKDIRAT, dfd, (long)"sub", 0755, 0, 0, 0) == 0,
          48);
    CHECK(S6(LX_SYS_RENAMEAT, dfd, (long)"f1", dfd, (long)"f2", 0, 0) ==
              0,
          49);
    CHECK(S(LX_SYS_STAT, (long)"f1", (long)&st, 0) == -LX_ENOENT,
          50);
    CHECK(S(LX_SYS_STAT, (long)"f2", (long)&st, 0) == 0, 51);
    /* rename replace existing file */
    fd = lx_openat(LX_AT_FDCWD, "f1", LX_O_WRONLY | LX_O_CREAT, 0644);
    CHECK(fd >= 0, 52);
    lx_write(fd, "new", 3);
    lx_close((int)fd);
    CHECK(S(LX_SYS_RENAME, (long)"f1", (long)"f2", 0) == 0, 53);
    fd = lx_openat(LX_AT_FDCWD, "f2", LX_O_RDONLY, 0);
    CHECK(lx_read(fd, buf, 3) == 3 && buf[0] == 'n', 54);
    lx_close((int)fd);
    /* unlink/rmdir errno distinction */
    CHECK(S(LX_SYS_UNLINK, (long)"sub", 0, 0) == -LX_EISDIR, 55);
    CHECK(S(84, (long)"f2", 0, 0) == -LX_ENOTDIR, 56);
    CHECK(S6(LX_SYS_UNLINKAT, dfd, (long)"sub", LX_AT_REMOVEDIR, 0,
             0, 0) == 0,
          57);
    /* readlink errors; symlink is real since M14 */
    CHECK(S6(LX_SYS_READLINKAT, dfd, (long)"f2", (long)buf, 64, 0,
             0) == -LX_EINVAL,
          58);
    CHECK(S6(LX_SYS_READLINK, (long)"/non-esiste", (long)buf, 64, 0,
             0, 0) == -LX_ENOENT,
          59);
    CHECK(S(LX_SYS_SYMLINK, (long)"f2", (long)"link", 0) == 0,
          60);
    CHECK(S(LX_SYS_UNLINK, (long)"link", 0, 0) == 0, 183);
    /* access/faccessat with real mode check */
    CHECK(S(LX_SYS_CHMOD, (long)"f2", 0000, 0) == 0, 61);
    CHECK(S(LX_SYS_ACCESS, (long)"f2", 4, 0) == -LX_EACCES, 62);
    CHECK(S6(LX_SYS_FACCESSAT, dfd, (long)"f2", 4, 0, 0, 0) ==
              -LX_EACCES,
          63);
    CHECK(S6(LX_SYS_FACCESSAT2, dfd, (long)"f2", 0, 0, 0, 0) == 0,
          64);
    CHECK(S(LX_SYS_CHMOD, (long)"f2", 0644, 0) == 0, 65);
    CHECK(S(LX_SYS_ACCESS, (long)"f2", 6, 0) == 0, 66);
    /* statx */
    unsigned char stx[256];
    for (int i = 0; i < 256; i++) stx[i] = 0;
    CHECK(S6(LX_SYS_STATX, dfd, (long)"f2", 0, 0x7ff, (long)stx, 0) ==
              0,
          67);
    CHECK(*(unsigned short *)(stx + 28) ==
              (unsigned short)(0100000 | 0644),
          68);
    CHECK(*(long *)(stx + 40) == 3, 69); /* stx_size */
    /* lstat, fchmod/fchmodat, renameat2, linkat EPERM,
     * symlinkat real since M14 */
    CHECK(S(LX_SYS_LSTAT, (long)"f2", (long)&st, 0) == 0 &&
              st.st_size == 3,
          170);
    fd = lx_openat(LX_AT_FDCWD, "f2", LX_O_RDWR, 0);
    CHECK(fd >= 0, 171);
    CHECK(S(LX_SYS_FCHMOD, fd, 0600, 0) == 0, 172);
    CHECK(S(LX_SYS_FSTAT, fd, (long)&st, 0) == 0 &&
              (st.st_mode & 0777) == 0600,
          173);
    CHECK(S6(LX_SYS_FCHMODAT, dfd, (long)"f2", 0640, 0, 0, 0) == 0,
          174);
    CHECK(S(LX_SYS_STAT, (long)"f2", (long)&st, 0) == 0 &&
              (st.st_mode & 0777) == 0640,
          175);
    CHECK(S(LX_SYS_FCHMOD, fd, 0644, 0) == 0, 176);
    lx_close((int)fd);
    CHECK(S6(LX_SYS_RENAMEAT2, dfd, (long)"f2", dfd, (long)"f2b", 0,
             0) == 0,
          177);
    CHECK(S6(LX_SYS_RENAMEAT2, dfd, (long)"f2b", dfd, (long)"f2", 1,
             0) == -LX_EINVAL,
          178); /* RENAME_NOREPLACE: declared unsupported */
    CHECK(S6(LX_SYS_RENAMEAT2, dfd, (long)"f2b", dfd, (long)"f2", 0,
             0) == 0,
          179);
    /* renameat (264) direct: dirfd form, AT_FDCWD form,
     * missing source ENOENT, bad dirfd EBADF */
    CHECK(S6(LX_SYS_RENAMEAT, dfd, (long)"f2", dfd, (long)"f2r", 0,
             0) == 0,
          185);
    CHECK(S6(LX_SYS_NEWFSTATAT, dfd, (long)"f2r", (long)&st, 0, 0,
             0) == 0 &&
              st.st_size == 3,
          186);
    CHECK(S6(LX_SYS_RENAMEAT, LX_AT_FDCWD, (long)"f2r",
             LX_AT_FDCWD, (long)"f2", 0, 0) == 0,
          187);
    CHECK(S6(LX_SYS_RENAMEAT, dfd, (long)"non-esiste", dfd,
             (long)"f2x", 0, 0) == -LX_ENOENT,
          188);
    CHECK(S6(LX_SYS_RENAMEAT, 999, (long)"f2", dfd, (long)"f2x", 0,
             0) == -LX_EBADF,
          189);
    CHECK(S6(265, dfd, (long)"f2", dfd, (long)"link1", 0, 0) ==
              -LX_EPERM,
          180); /* linkat */
    CHECK(S6(266, (long)"f2", dfd, (long)"link2", 0, 0, 0) == 0,
          181); /* symlinkat */
    CHECK(S6(LX_SYS_UNLINKAT, dfd, (long)"link2", 0, 0, 0, 0) ==
              0,
          184);
    CHECK(S(86, (long)"f2", (long)"link3", 0) == -LX_EPERM, 182);
    /* fchdir */
    CHECK(S(LX_SYS_CHDIR, (long)"/", 0, 0) == 0, 70);
    CHECK(S(LX_SYS_FCHDIR, dfd, 0, 0) == 0, 71);
    CHECK(S(LX_SYS_GETCWD, (long)cwd, sizeof(cwd), 0) > 0 &&
              seq(cwd, "/home/m12dir"),
          72);
    lx_close((int)dfd);
    /* rename with an open fd: the fd follows the new name */
    fd = lx_openat(LX_AT_FDCWD, "f2", LX_O_RDONLY, 0);
    CHECK(fd >= 0, 160);
    CHECK(S(LX_SYS_RENAME, (long)"f2", (long)"f3", 0) == 0, 161);
    CHECK(lx_read(fd, buf, 3) == 3 && buf[0] == 'n', 162);
    lx_close((int)fd);
    CHECK(S(LX_SYS_RENAME, (long)"f3", (long)"f2", 0) == 0, 163);
    /* cwd follows a renamed directory */
    CHECK(S(LX_SYS_MKDIR, (long)"sub2", 0755, 0) == 0, 164);
    CHECK(S(LX_SYS_CHDIR, (long)"sub2", 0, 0) == 0, 165);
    CHECK(S(LX_SYS_RENAME, (long)"/home/m12dir/sub2",
            (long)"/home/m12dir/sub3", 0) == 0, 166);
    CHECK(S(LX_SYS_GETCWD, (long)cwd, sizeof(cwd), 0) > 0 &&
              seq(cwd, "/home/m12dir/sub3"),
          167);
    CHECK(S(LX_SYS_CHDIR, (long)"..", 0, 0) == 0, 168);
    CHECK(S(84, (long)"sub3", 0, 0) == 0, 169);
    /* cwd identity (review M2): replaced cwd dir */
    CHECK(S(LX_SYS_MKDIR, (long)"cwdA", 0755, 0) == 0, 390);
    CHECK(S(LX_SYS_MKDIR, (long)"cwdB", 0755, 0) == 0, 391);
    CHECK(S(LX_SYS_CHDIR, (long)"cwdA", 0, 0) == 0, 392);
    CHECK(S(LX_SYS_RENAME, (long)"/home/m12dir/cwdB",
            (long)"/home/m12dir/cwdA", 0) == 0,
          393);
    CHECK(S(LX_SYS_GETCWD, (long)cwd, sizeof(cwd), 0) ==
              -LX_ENOENT,
          394); /* path now names another inode: honest ENOENT */
    CHECK(S(LX_SYS_STAT, (long)"../f2", (long)&st, 0) ==
              -LX_ENOENT,
          395); /* relative resolve does not redirect */
    CHECK(lx_openat(LX_AT_FDCWD, "../f2", LX_O_RDONLY, 0) ==
              -LX_ENOENT,
          396);
    CHECK(S(LX_SYS_CHDIR, (long)"/home/m12dir", 0, 0) == 0, 397);
    CHECK(S(84, (long)"cwdA", 0, 0) == 0, 398);
    /* removed + recreated cwd */
    CHECK(S(LX_SYS_MKDIR, (long)"cwdC", 0755, 0) == 0, 399);
    CHECK(S(LX_SYS_CHDIR, (long)"cwdC", 0, 0) == 0, 400);
    CHECK(S(84, (long)"/home/m12dir/cwdC", 0, 0) == 0, 401);
    CHECK(S(LX_SYS_MKDIR, (long)"/home/m12dir/cwdC", 0755, 0) ==
              0,
          402);
    CHECK(S(LX_SYS_GETCWD, (long)cwd, sizeof(cwd), 0) ==
              -LX_ENOENT,
          403);
    CHECK(S(LX_SYS_CHDIR, (long)"/home/m12dir", 0, 0) == 0, 404);
    CHECK(S(84, (long)"cwdC", 0, 0) == 0, 405);
    /* rename above cwd that overflows 128: explicit invalidate */
    {
        char na[49], nb[49], nc[31], oldp[80], newp[80];
        for (int i = 0; i < 40; i++) na[i] = 'a';
        na[40] = 0;
        for (int i = 0; i < 40; i++) nb[i] = 'b';
        nb[40] = 0;
        for (int i = 0; i < 30; i++) nc[i] = 'c';
        nc[30] = 0;
        CHECK(S(LX_SYS_MKDIR, (long)na, 0755, 0) == 0, 406);
        CHECK(S(LX_SYS_CHDIR, (long)na, 0, 0) == 0, 407);
        CHECK(S(LX_SYS_MKDIR, (long)nb, 0755, 0) == 0, 408);
        CHECK(S(LX_SYS_CHDIR, (long)nb, 0, 0) == 0, 409);
        CHECK(S(LX_SYS_MKDIR, (long)nc, 0755, 0) == 0, 410);
        CHECK(S(LX_SYS_CHDIR, (long)nc, 0, 0) == 0, 411);
        /* cwd is 125 bytes; renaming a*40 -> a*48 makes it 133 */
        const char *pre = "/home/m12dir/";
        int j = 0;
        for (int i = 0; pre[i]; i++) oldp[j++] = pre[i];
        for (int i = 0; i < 40; i++) oldp[j++] = 'a';
        oldp[j] = 0;
        j = 0;
        for (int i = 0; pre[i]; i++) newp[j++] = pre[i];
        for (int i = 0; i < 48; i++) newp[j++] = 'a';
        newp[j] = 0;
        CHECK(S(LX_SYS_RENAME, (long)oldp, (long)newp, 0) == 0,
              412);
        CHECK(S(LX_SYS_GETCWD, (long)cwd, sizeof(cwd), 0) ==
                  -LX_ENOENT,
              413); /* invalidated, not stale */
        CHECK(S(LX_SYS_STAT, (long)"x", (long)&st, 0) ==
                  -LX_ENOENT,
              414);
        CHECK(S(LX_SYS_RENAME, (long)newp, (long)oldp, 0) == 0,
              415);
        CHECK(S(LX_SYS_CHDIR, (long)"/home/m12dir", 0, 0) == 0,
              416);
        char deep[128];
        j = 0;
        for (int i = 0; i < 40; i++) deep[j++] = 'a';
        deep[j++] = '/';
        for (int i = 0; i < 40; i++) deep[j++] = 'b';
        deep[j++] = '/';
        for (int i = 0; i < 30; i++) deep[j++] = 'c';
        deep[j] = 0;
        CHECK(S(84, (long)deep, 0, 0) == 0, 417);
        deep[81] = 0; /* a*40/b*40 */
        CHECK(S(84, (long)deep, 0, 0) == 0, 418);
        CHECK(S(84, (long)na, 0, 0) == 0, 419);
    }
    CHECK(S(LX_SYS_CHDIR, (long)"/", 0, 0) == 0, 73);
    put("M12-FS-OK\n");

    /* ---------- prctl / arch / groups / prlimit --------------- */
    CHECK(S(LX_SYS_PRCTL, 15, (long)"m12name", 0) == 0, 74);
    char namebuf[16];
    CHECK(S(LX_SYS_PRCTL, 16, (long)namebuf, 0) == 0, 75);
    CHECK(seq(namebuf, "m12name"), 76);
    CHECK(S(LX_SYS_PRCTL, 3, 0, 0) == 1, 77);
    CHECK(S(LX_SYS_PRCTL, 4, 0, 0) == 0, 78);
    CHECK(S(LX_SYS_PRCTL, 3, 0, 0) == 0, 79);
    CHECK(S(LX_SYS_PRCTL, 4, 1, 0) == 0, 80);
    CHECK(S(LX_SYS_PRCTL, 9999, 0, 0) == -LX_EINVAL, 81);
    unsigned long gs = 0;
    static char gs_area[64];
    CHECK(S(LX_SYS_ARCH_PRCTL, LX_ARCH_SET_GS, (long)gs_area, 0) == 0,
          82);
    CHECK(S(LX_SYS_ARCH_PRCTL, LX_ARCH_GET_GS, (long)&gs, 0) == 0 &&
              gs == (unsigned long)gs_area,
          83);
    CHECK(S(LX_SYS_ARCH_PRCTL, 0x1001, 0, 0) == 0, 84);
    int groups[4];
    CHECK(S(LX_SYS_GETGROUPS, 4, (long)groups, 0) == 1, 85);
    unsigned long rlim[2];
    CHECK(S6(LX_SYS_PRLIMIT64, 0, 7, 0, (long)rlim, 0, 0) == 0 &&
              rlim[0] == 32,
          86);
    put("M12-PRCTL-OK\n");

    /* ---------- hostile 64-bit fd (review C1) + LOW --------- */
    {
        long hfd = lx_openat(LX_AT_FDCWD, "/home/m12dir/f2",
                             LX_O_RDWR, 0);
        long hdfd = lx_openat(LX_AT_FDCWD, "/home/m12dir",
                              LX_O_RDONLY | LX_O_DIRECTORY, 0);
        CHECK(hfd >= 3 && hdfd >= 3, 300);
        long hostile = (1L << 32) | hfd; /* truncates to hfd */
        long hostile_d = (1L << 32) | hdfd;
        char hb[8];
        CHECK(lx_read(hostile, hb, 1) == -LX_EBADF, 301);
        CHECK(lx_write(hostile, "x", 1) == -LX_EBADF, 302);
        CHECK(lx_close(hostile) == -LX_EBADF, 303);
        CHECK(S(LX_SYS_FSTAT, hostile, (long)&st, 0) == -LX_EBADF,
              304);
        CHECK(S6(LX_SYS_LSEEK, hostile, 0, LX_SEEK_SET, 0, 0, 0) ==
                  -LX_EBADF,
              305);
        CHECK(S(LX_SYS_IOCTL, hostile, LX_TIOCGWINSZ, (long)hb) ==
                  -LX_EBADF,
              306);
        CHECK(S(LX_SYS_IOCTL, hfd, LX_TIOCGWINSZ, (long)hb) ==
                  -LX_ENOTTY,
              307);
        CHECK(S6(LX_SYS_PREAD64, hostile, (long)hb, 1, 0, 0, 0) ==
                  -LX_EBADF,
              308);
        CHECK(S6(LX_SYS_PWRITE64, hostile, (long)"x", 1, 0, 0, 0) ==
                  -LX_EBADF,
              309);
        CHECK(S(LX_SYS_DUP, hostile, 0, 0) == -LX_EBADF, 310);
        CHECK(S(LX_SYS_DUP2, hostile, 10, 0) == -LX_EBADF, 311);
        CHECK(S(LX_SYS_DUP2, hfd, hostile, 0) == -LX_EINVAL, 312);
        CHECK(S6(LX_SYS_DUP3, hfd, hostile, 0, 0, 0, 0) ==
                  -LX_EINVAL,
              313);
        CHECK(S(LX_SYS_FCNTL, hostile, LX_F_GETFD, 0) == -LX_EBADF,
              314);
        CHECK(S(LX_SYS_FCNTL, hfd, LX_F_DUPFD, hostile) ==
                  -LX_EINVAL,
              315);
        CHECK(S(LX_SYS_FCHDIR, hostile_d, 0, 0) == -LX_EBADF, 316);
        CHECK(S(LX_SYS_FTRUNCATE, hostile, 1, 0) == -LX_EBADF, 317);
        CHECK(S(LX_SYS_FSYNC, hostile, 0, 0) == -LX_EBADF, 318);
        CHECK(S(LX_SYS_FDATASYNC, hostile, 0, 0) == -LX_EBADF, 319);
        CHECK(S(LX_SYS_FCHMOD, hostile, 0644, 0) == -LX_EBADF, 320);
        CHECK(S6(LX_SYS_GETDENTS64, hostile_d, (long)buf, 64, 0, 0,
                 0) == -LX_EBADF,
              321);
        CHECK(lx_mmap(0, 4096, LX_PROT_READ, LX_MAP_PRIVATE,
                      hostile, 0) == -LX_EBADF,
              322);
        CHECK(lx_openat(hostile_d, "f2", LX_O_RDONLY, 0) ==
                  -LX_EBADF,
              323);
        CHECK(S6(LX_SYS_NEWFSTATAT, hostile_d, (long)"", (long)&st,
                 LX_AT_EMPTY_PATH, 0, 0) == -LX_EBADF,
              324);
        CHECK(S6(LX_SYS_STATX, hostile_d, (long)"",
                 LX_AT_EMPTY_PATH, 0x7ff, (long)stx, 0) == -LX_EBADF,
              325);
        CHECK(S6(LX_SYS_STATX, hdfd, (long)"", LX_AT_EMPTY_PATH,
                 0x7ff, (long)stx, 0) == 0,
              326); /* real AT_EMPTY_PATH still works */
        CHECK(S6(LX_SYS_MKDIRAT, hostile_d, (long)"evil", 0755, 0,
                 0, 0) == -LX_EBADF,
              327);
        CHECK(S6(LX_SYS_UNLINKAT, hostile_d, (long)"f2", 0, 0, 0,
                 0) == -LX_EBADF,
              328);
        CHECK(S6(LX_SYS_RENAMEAT, hostile_d, (long)"f2", hdfd,
                 (long)"f9", 0, 0) == -LX_EBADF,
              329);
        CHECK(S6(LX_SYS_FCHMODAT, hostile_d, (long)"f2", 0777, 0,
                 0, 0) == -LX_EBADF,
              330);
        CHECK(S6(LX_SYS_FACCESSAT, hostile_d, (long)"f2", 0, 0, 0,
                 0) == -LX_EBADF,
              331);
        CHECK(S6(LX_SYS_READLINKAT, hostile_d, (long)"f2",
                 (long)buf, 64, 0, 0) == -LX_EBADF,
              332);
        CHECK(S(LX_SYS_FSTAT, 32, (long)&st, 0) == -LX_EBADF, 333);
        CHECK(S(LX_SYS_FSYNC, -1, 0, 0) == -LX_EBADF, 334);
        /* pread on a pipe is ESPIPE, distinct from EBADF */
        int pfds[2];
        CHECK(S(LX_SYS_PIPE, (long)pfds, 0, 0) == 0, 335);
        CHECK(S6(LX_SYS_PREAD64, pfds[0], (long)hb, 1, 0, 0, 0) ==
                  -LX_ESPIPE,
              336);
        lx_close(pfds[0]);
        lx_close(pfds[1]);
        /* hostile pid must not truncate onto a real process */
        CHECK(S(LX_SYS_KILL, (1L << 32) | pid, 0, 0) == -LX_ESRCH,
              337);
        /* the real fd survived every hostile call, process alive */
        CHECK(S6(LX_SYS_LSEEK, hfd, 0, LX_SEEK_SET, 0, 0, 0) == 0,
              338);
        CHECK(lx_read(hfd, hb, 3) == 3 && hb[0] == 'n', 339);
        lx_close((int)hfd);
        lx_close((int)hdfd);
        /* prctl SET_NAME padding is zero, no kernel stack leak */
        char nb[16];
        for (int i = 0; i < 16; i++) nb[i] = (char)0xaa;
        CHECK(S(LX_SYS_PRCTL, 15, (long)"a", 0) == 0, 340);
        CHECK(S(LX_SYS_PRCTL, 16, (long)nb, 0) == 0, 341);
        CHECK(nb[0] == 'a', 342);
        for (int i = 1; i < 16; i++)
            CHECK(nb[i] == 0, 343);
        CHECK(S(LX_SYS_PRCTL, 15, (long)"m12name", 0) == 0, 344);
        /* getgroups negative size: EINVAL, writes nothing */
        groups[0] = 4242;
        CHECK(S(LX_SYS_GETGROUPS, -1, (long)groups, 0) ==
                  -LX_EINVAL,
              345);
        CHECK(groups[0] == 4242, 346);
        CHECK(S(LX_SYS_GETGROUPS, 0, 0, 0) == 1, 347);
        /* getrusage who validation */
        unsigned char ru[144];
        CHECK(S(LX_SYS_GETRUSAGE, 0, (long)ru, 0) == 0, 348);
        CHECK(S(LX_SYS_GETRUSAGE, 1, (long)ru, 0) == 0, 349);
        CHECK(S(LX_SYS_GETRUSAGE, -1, (long)ru, 0) == 0, 350);
        CHECK(S(LX_SYS_GETRUSAGE, 99, (long)ru, 0) == -LX_EINVAL,
              351);
        CHECK(S(LX_SYS_GETRUSAGE, -2, (long)ru, 0) == -LX_EINVAL,
              352);
        /* vfork = fork, parent not suspended (declared) */
        child = S(LX_SYS_VFORK, 0, 0, 0);
        CHECK(child >= 0, 353);
        if (child == 0)
            lx_exit_group(7);
        CHECK(wait_code(child) == 7, 354);
        put("M12-HOSTILE-FD-OK\n");
    }

    /* cwd/umask shared across threads (review M2): a chdir and
     * umask from a sibling thread move the whole process. */
    {
        extern long m12_chdir_thread(void *);
        void *stack = (void *)lx_mmap(0, 65536,
                                      LX_PROT_READ | LX_PROT_WRITE,
                                      LX_MAP_PRIVATE |
                                          LX_MAP_ANONYMOUS,
                                      -1, 0);
        CHECK((long)stack > 0, 420);
        int ptid = 0, ctid = 0;
        long tid = m12_clone_thread((void *)m12_chdir_thread, 0,
                                    (char *)stack + 65536,
                                    THREAD_FLAGS, &ptid, &ctid, 0);
        CHECK(tid > 0, 421);
        int spins = 0;
        while (ctid != 0 && spins < 500) {
            struct lx_timespec to = {0, 10 * 1000 * 1000};
            S6(LX_SYS_FUTEX, (long)&ctid,
               LX_FUTEX_WAIT | LX_FUTEX_PRIVATE, ctid, (long)&to,
               0, 0);
            spins++;
        }
        CHECK(ctid == 0, 422);
        CHECK(S(LX_SYS_GETCWD, (long)cwd, sizeof(cwd), 0) > 0 &&
                  seq(cwd, "/home/m12dir"),
              423); /* leader sees the thread's chdir */
        CHECK(S(LX_SYS_UMASK, 022, 0, 0) == 027, 424);
        CHECK(S(LX_SYS_CHDIR, (long)"/", 0, 0) == 0, 425);
        put("M12-CWD-OK\n");
    }

    /* ---------- memory ---------------------------------------- */
    void *page = (void *)lx_mmap(0, 8192,
                                 LX_PROT_READ | LX_PROT_WRITE,
                                 LX_MAP_PRIVATE | LX_MAP_ANONYMOUS,
                                 -1, 0);
    CHECK((long)page > 0, 87);
    ((volatile int *)page)[0] = 111;
    ((volatile int *)page)[1024] = 222;
    CHECK(S(LX_SYS_MADVISE, (long)page, 4096, LX_MADV_DONTNEED) == 0,
          88);
    CHECK(((volatile int *)page)[0] == 0, 89);
    CHECK(((volatile int *)page)[1024] == 222, 90);
    CHECK(S(LX_SYS_MADVISE, (long)page, 4096, 999) == -LX_EINVAL,
          91);
    /* madvise validates addr/len for advisory advice too */
    CHECK(S(LX_SYS_MADVISE, (long)page + 1, 4096, 0) == -LX_EINVAL,
          355);
    CHECK(S(LX_SYS_MADVISE, (long)page, -4096, 0) == -LX_EINVAL,
          356);
    CHECK(S(LX_SYS_MADVISE, (long)page, 4096, 0) == 0, 357);
    CHECK(S(LX_SYS_MADVISE, 0, 4096, LX_MADV_DONTNEED) ==
              -LX_EINVAL,
          358);
    /* mremap grow with copy, shrink in place */
    void *grown = (void *)S6(LX_SYS_MREMAP, (long)page, 8192, 16384,
                             LX_MREMAP_MAYMOVE, 0, 0);
    CHECK((long)grown > 0, 92);
    CHECK(((volatile int *)grown)[1024] == 222, 93);
    ((volatile int *)grown)[3000] = 333;
    CHECK(((volatile int *)grown)[3000] == 333, 94);
    void *shrunk = (void *)S6(LX_SYS_MREMAP, (long)grown, 16384,
                              4096, 0, 0, 0);
    CHECK(shrunk == grown, 95);
    /* partial munmap: second page survives */
    void *two = (void *)lx_mmap(0, 8192, LX_PROT_READ | LX_PROT_WRITE,
                                LX_MAP_PRIVATE | LX_MAP_ANONYMOUS,
                                -1, 0);
    CHECK((long)two > 0, 96);
    ((volatile int *)two)[1024] = 777;
    CHECK(lx_munmap(two, 4096) == 0, 97);
    CHECK(((volatile int *)two)[1024] == 777, 98);
    child = S(LX_SYS_FORK, 0, 0, 0);
    if (child == 0) {
        install(LX_SIGSEGV, LX_SIG_DFL);
        volatile int v = ((volatile int *)two)[0];
        lx_exit_group(v == 777 ? 0 : 3);
    }
    {
        int st2 = 0;
        CHECK(S6(LX_SYS_WAIT4, child, (long)&st2, 0, 0, 0, 0) ==
                  child,
              99);
        CHECK((st2 & 0x7f) == LX_SIGSEGV, 100);
    }
    /* MAP_SHARED honest ENOSYS, hostile pointers EFAULT */
    CHECK(lx_mmap(0, 4096, LX_PROT_READ | LX_PROT_WRITE,
                  LX_MAP_SHARED | LX_MAP_ANONYMOUS, -1, 0) == -38,
          120);
    CHECK(lx_read(0, (void *)0x1000, 4) == -LX_EFAULT, 121);
    CHECK(S(LX_SYS_STAT, (long)"/etc/motd", 0x1000, 0) == -LX_EFAULT,
          122);
    /* brk grow/shrink */
    long brk0 = lx_brk(0);
    CHECK(brk0 > 0, 123);
    CHECK(lx_brk((void *)(brk0 + 8192)) == brk0 + 8192, 124);
    ((volatile char *)brk0)[0] = 5;
    CHECK(((volatile char *)brk0)[0] == 5, 125);
    CHECK(lx_brk((void *)brk0) == brk0, 126);
    put("M12-MEM-OK\n");

    /* ---------- concurrent pwrite/pread/mremap (review H1) -- */
    {
        /* Two processes hammer pwrite/pread/mremap with distinct
         * patterns: a shared unlocked kernel bounce buffer would
         * cross-contaminate bytes under preemption. */
        long kids[2];
        for (int k = 0; k < 2; k++) {
            kids[k] = S(LX_SYS_FORK, 0, 0, 0);
            CHECK(kids[k] >= 0, 370);
            if (kids[k] == 0) {
                unsigned char *b = (unsigned char *)lx_mmap(
                    0, 16384, LX_PROT_READ | LX_PROT_WRITE,
                    LX_MAP_PRIVATE | LX_MAP_ANONYMOUS, -1, 0);
                if ((long)b <= 0)
                    lx_exit_group(71);
                long cfd = lx_openat(
                    LX_AT_FDCWD,
                    k ? "/home/m12conc1" : "/home/m12conc0",
                    LX_O_RDWR | LX_O_CREAT | LX_O_TRUNC, 0644);
                if (cfd < 0)
                    lx_exit_group(72);
                for (int it = 0; it < 60; it++) {
                    unsigned char pat =
                        (unsigned char)(0x41 + k * 0x40 + (it & 0x1f));
                    for (int i = 0; i < 4096; i++)
                        b[i] = (unsigned char)(pat + (i & 7));
                    if (S6(LX_SYS_PWRITE64, cfd, (long)b, 4096, 0,
                           0, 0) != 4096)
                        lx_exit_group(73);
                    S(24, 0, 0, 0); /* sched_yield */
                    for (int i = 0; i < 4096; i++)
                        b[8192 + i] = 0;
                    if (S6(LX_SYS_PREAD64, cfd, (long)(b + 8192),
                           4096, 0, 0, 0) != 4096)
                        lx_exit_group(74);
                    for (int i = 0; i < 4096; i++)
                        if (b[8192 + i] !=
                            (unsigned char)(pat + (i & 7)))
                            lx_exit_group(75); /* crossed bytes */
                    /* mremap grow must copy this process's bytes */
                    unsigned char *m = (unsigned char *)lx_mmap(
                        0, 8192, LX_PROT_READ | LX_PROT_WRITE,
                        LX_MAP_PRIVATE | LX_MAP_ANONYMOUS, -1, 0);
                    if ((long)m <= 0)
                        lx_exit_group(76);
                    for (int i = 0; i < 8192; i++)
                        m[i] = (unsigned char)(pat ^ (i >> 4));
                    unsigned char *g = (unsigned char *)S6(
                        LX_SYS_MREMAP, (long)m, 8192, 16384,
                        LX_MREMAP_MAYMOVE, 0, 0);
                    if ((long)g <= 0)
                        lx_exit_group(77);
                    S(24, 0, 0, 0);
                    for (int i = 0; i < 8192; i++)
                        if (g[i] !=
                            (unsigned char)(pat ^ (i >> 4)))
                            lx_exit_group(78);
                    lx_munmap(g, 16384);
                }
                lx_close((int)cfd);
                lx_exit_group(0);
            }
        }
        CHECK(wait_code(kids[0]) == 0, 371);
        CHECK(wait_code(kids[1]) == 0, 372);
        put("M12-CONC-OK\n");
    }

    /* ---------- signals --------------------------------------- */
    install(LX_SIGINT, (void *)h_int);
    install(LX_SIGTERM, (void *)h_term);
    install(LX_SIGABRT, (void *)h_abrt);
    CHECK(S(LX_SYS_KILL, pid, LX_SIGINT, 0) == 0 && g_int == 1, 130);
    CHECK(S(LX_SYS_KILL, pid, LX_SIGTERM, 0) == 0 && g_term == 1,
          131);
    CHECK(S(LX_SYS_KILL, pid, LX_SIGABRT, 0) == 0 && g_abrt == 1,
          132);
    CHECK(S(LX_SYS_KILL, 99999, LX_SIGTERM, 0) == -LX_ESRCH, 133);
    /* SIGCHLD + waitid */
    install(LX_SIGCHLD, (void *)h_chld);
    child = S(LX_SYS_FORK, 0, 0, 0);
    if (child == 0)
        lx_exit_group(9);
    unsigned char info[128];
    for (int i = 0; i < 128; i++) info[i] = 0;
    long wr = S6(LX_SYS_WAITID, 1, child, (long)info, 4, 0, 0);
    CHECK(wr == 0 || wr == -LX_EINTR, 134);
    if (wr == -LX_EINTR) {
        wr = S6(LX_SYS_WAITID, 1, child, (long)info, 4, 0, 0);
        CHECK(wr == 0, 135);
    }
    CHECK(*(int *)(info + 16) == (int)child, 136); /* si_pid */
    CHECK(*(int *)(info + 20) == (int)S(LX_SYS_GETUID, 0, 0, 0),
          359); /* si_uid is the child's, not the parent's */
    CHECK(*(int *)(info + 24) == 9, 137);          /* si_status */
    CHECK(*(int *)(info + 8) == 1, 138);           /* CLD_EXITED */
    /* waitid WNOHANG with running child: zeroed siginfo */
    child = S(LX_SYS_FORK, 0, 0, 0);
    if (child == 0) {
        struct lx_timespec ts = {0, 200 * 1000 * 1000};
        S(LX_SYS_NANOSLEEP, (long)&ts, 0, 0);
        lx_exit_group(6);
    }
    for (int i = 0; i < 128; i++) info[i] = 0xaa;
    CHECK(S6(LX_SYS_WAITID, 1, child, (long)info, 4 | 1, 0, 0) == 0,
          139);
    CHECK(*(int *)(info + 16) == 0, 140);
    CHECK(wait_code(child) == 6, 141);
    CHECK(S6(LX_SYS_WAITID, 1, 99999, (long)info, 4, 0, 0) ==
              -LX_ECHILD,
          142);
    /* waitid/wait4 with a bad out-pointer: EFAULT and the child
     * stays waitable (status not lost with the reap) */
    child = S(LX_SYS_FORK, 0, 0, 0);
    if (child == 0)
        lx_exit_group(9);
    {
        struct lx_timespec ts = {0, 100 * 1000 * 1000};
        S(LX_SYS_NANOSLEEP, (long)&ts, 0, 0);
    }
    CHECK(S6(LX_SYS_WAITID, 1, child, 0x1000, 4, 0, 0) ==
              -LX_EFAULT,
          360);
    CHECK(S6(LX_SYS_WAIT4, child, 0x1000, 1, 0, 0, 0) ==
              -LX_EFAULT,
          361);
    CHECK(wait_code(child) == 9, 362);
    /* hostile wait4 pid does not truncate onto a real child */
    child = S(LX_SYS_FORK, 0, 0, 0);
    if (child == 0) {
        struct lx_timespec ts = {0, 100 * 1000 * 1000};
        S(LX_SYS_NANOSLEEP, (long)&ts, 0, 0);
        lx_exit_group(6);
    }
    CHECK(S6(LX_SYS_WAIT4, (1L << 32) | child, 0, 1, 0, 0, 0) ==
              -LX_ECHILD,
          363);
    CHECK(wait_code(child) == 6, 364);
    /* rt_sigsuspend: child wakes us with SIGUSR1 */
    install(LX_SIGUSR1, (void *)h_usr1);
    child = S(LX_SYS_FORK, 0, 0, 0);
    if (child == 0) {
        struct lx_timespec ts = {0, 50 * 1000 * 1000};
        S(LX_SYS_NANOSLEEP, (long)&ts, 0, 0);
        S(LX_SYS_KILL, pid, LX_SIGUSR1, 0);
        lx_exit_group(0);
    }
    unsigned long empty_mask = 0;
    long sr = S6(LX_SYS_RT_SIGSUSPEND, (long)&empty_mask, 8, 0, 0, 0,
                 0);
    CHECK(sr == -LX_EINTR && g_usr1 >= 1, 143);
    CHECK(wait_code(child) == 0, 144);
    put("M12-SIGNAL-OK\n");

    /* ---------- threads: exact counter under futex mutex ------ */
    g_counter = 0;
    g_barrier_gen = 0;
    g_barrier_n = 0;
    int ctids[NTHREADS];
    for (int i = 0; i < NTHREADS; i++) {
        void *stack = (void *)lx_mmap(0, 65536,
                                      LX_PROT_READ | LX_PROT_WRITE,
                                      LX_MAP_PRIVATE |
                                          LX_MAP_ANONYMOUS,
                                      -1, 0);
        CHECK((long)stack > 0, 150);
        int ptid = 0;
        ctids[i] = 0;
        long tid = m12_clone_thread((void *)counter_fn, 0,
                                    (char *)stack + 65536,
                                    THREAD_FLAGS, &ptid, &ctids[i],
                                    0);
        CHECK(tid > 0 && ptid == (int)tid, 151);
    }
    for (int i = 0; i < NTHREADS; i++) {
        int spins = 0;
        while (ctids[i] != 0 && spins < 500) {
            struct lx_timespec to = {0, 100 * 1000 * 1000};
            S6(LX_SYS_FUTEX, (long)&ctids[i],
               LX_FUTEX_WAIT | LX_FUTEX_PRIVATE, ctids[i], (long)&to,
               0, 0);
            spins++;
        }
        CHECK(ctids[i] == 0, 152);
    }
    CHECK(g_counter == NTHREADS * PER_THREAD, 153);
    put("M12-THREAD-OK\n");
    put("M12-APP-OK\n");
    return 13;
}

__asm__(
    ".globl _start\n"
    "_start:\n"
    "  mov %rsp, %rdi\n"
    "  and $-16, %rsp\n"
    "  call m12_main\n"
    "  mov %rax, %rdi\n"
    "  mov $231, %eax\n"
    "  syscall\n"
    "  hlt\n");
