/* linux-posix: named Linux-ABI app proving the M11 fase 5
 * surface — pipes, signals, fork, clone+futex threads,
 * getdents64, mprotect, poll, fcntl, honest ENOSYS.
 * Exit code 11 on full success; a failed check prints
 * POSIX-FAIL <n> and exits with that number. */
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
    char buf[16] = "POSIX-FAIL ";
    int i = 11;
    if (n >= 10) buf[i++] = (char)('0' + n / 10);
    buf[i++] = (char)('0' + n % 10);
    buf[i++] = '\n';
    lx_write(1, buf, (lx_ulong)i);
    lx_exit_group(n);
}
#define CHECK(cond, n) do { if (!(cond)) fail(n); } while (0)

static volatile int g_usr1, g_usr2, g_pipe_sig, g_segv;
static void h_usr1(int s) { (void)s; g_usr1++; }
static void h_usr2(int s) { (void)s; g_usr2++; }
static void h_pipe(int s) { (void)s; g_pipe_sig++; }
static void *g_recover_rip;
static void h_segv_recover(int s, void *info, void *uc)
{
    (void)s; (void)info; g_segv++;
    /* ucontext: uc_flags(8) uc_link(8) uc_stack(24) then
     * mcontext gregset; REG_RIP index 16. */
    unsigned long *gregs = (unsigned long *)((char *)uc + 40);
    gregs[16] = (unsigned long)g_recover_rip;
}
static void install(int sig, void *handler, unsigned long flags)
{
    struct lx_sigaction sa;
    for (int i = 0; i < (int)sizeof(sa); i++) ((char *)&sa)[i] = 0;
    sa.handler = handler;
    sa.flags = flags;
    if (lx_sys6(LX_SYS_RT_SIGACTION, sig, (lx_long)&sa, 0, 8, 0, 0) != 0)
        fail(90);
}
static int wait_status(long pid)
{
    int st = 0;
    long r = lx_sys6(LX_SYS_WAIT4, pid, (lx_long)&st, 0, 0, 0, 0);
    if (r != pid)
        return -1;
    return st;
}
#define W_EXITED(st) (((st) & 0x7f) == 0)
#define W_CODE(st) (((st) >> 8) & 0xff)
#define W_SIGNALED(st) (((st) & 0x7f) != 0 && ((st) & 0x7f) != 0x7f)
#define W_SIG(st) ((st) & 0x7f)

/* clone thread entry trampoline: the child resumes on a fresh
 * stack with rax=0; r12=fn r13=arg survive the syscall. */
__asm__(
    ".globl lx_clone_thread\n"
    "lx_clone_thread:\n"
    "  push %rbx\n  push %r12\n  push %r13\n  push %r14\n  push %r15\n"
    "  mov %rdi, %r12\n"          /* fn */
    "  mov %rsi, %r13\n"          /* arg */
    "  mov %rdx, %rsi\n"          /* stack top */
    "  mov %rcx, %rdi\n"          /* flags */
    "  mov %r8, %rdx\n"           /* ptid */
    "  mov %r9, %r10\n"           /* ctid */
    "  mov 48(%rsp), %r8\n"       /* tls (7th arg) */
    "  xor %r9d, %r9d\n"
    "  mov $56, %eax\n  syscall\n"
    "  test %rax, %rax\n  jnz clone_parent_label\n"
    "  mov %r13, %rdi\n  call *%r12\n"
    "  mov %rax, %rdi\n  mov $60, %eax\n  syscall\n"
    "  hlt\n"
    "clone_parent_label: pop %r15\n  pop %r14\n  pop %r13\n  pop %r12\n  pop %rbx\n  ret\n");
extern long lx_clone_thread(void *fn, void *arg, void *stack_top,
                            unsigned long flags, int *ptid, int *ctid,
                            void *tls);

static volatile int g_counter;
static volatile int g_thread_tid_ok;
struct tls_block { void *self; long value; };
static long thread_fn(void *arg)
{
    (void)arg;
    long tid = lx3(LX_SYS_GETTID, 0, 0, 0);
    long pid = lx_getpid();
    g_thread_tid_ok = tid > 0 && tid != pid;
    /* FS TLS: fs:0 must be our block, value preserved. */
    struct tls_block *tb;
    __asm__ volatile("mov %%fs:0, %0" : "=r"(tb));
    if (!tb || tb->self != tb || tb->value != 0x77)
        return 5;
    tb->value = 0x78;
    __asm__ volatile("" ::: "memory");
    g_counter = 42;
    lx_sys6(LX_SYS_FUTEX, (lx_long)&g_counter,
            LX_FUTEX_WAKE | LX_FUTEX_PRIVATE, 1, 0, 0, 0);
    return 7;
}

void _start(void)
{
    long pid = lx_getpid();
    CHECK(pid > 0, 1);

    /* --- signals: handler, mask, pending --- */
    install(LX_SIGUSR1, (void *)h_usr1, 0);
    install(LX_SIGUSR2, (void *)h_usr2, 0);
    CHECK(lx3(LX_SYS_KILL, pid, LX_SIGUSR1, 0) == 0, 2);
    CHECK(g_usr1 == 1, 3);
    unsigned long block = 1UL << (LX_SIGUSR2 - 1), old = 0;
    CHECK(lx_sys6(LX_SYS_RT_SIGPROCMASK, LX_SIG_BLOCK,
                  (lx_long)&block, (lx_long)&old, 8, 0, 0) == 0, 4);
    CHECK(lx3(LX_SYS_KILL, pid, LX_SIGUSR2, 0) == 0, 5);
    CHECK(g_usr2 == 0, 6);
    unsigned long pending = 0;
    CHECK(lx_sys6(LX_SYS_RT_SIGPENDING, (lx_long)&pending, 8, 0,
                  0, 0, 0) == 0, 7);
    CHECK(pending & (1UL << (LX_SIGUSR2 - 1)), 8);
    CHECK(lx_sys6(LX_SYS_RT_SIGPROCMASK, LX_SIG_UNBLOCK,
                  (lx_long)&block, 0, 8, 0, 0) == 0, 9);
    CHECK(g_usr2 == 1, 10);
    put("LINUX-SIGNAL-OK\n");

    /* --- pipe + fork + poll + EOF + wait4 --- */
    int fds[2];
    CHECK(lx3(LX_SYS_PIPE2, (lx_long)fds, LX_O_CLOEXEC, 0) == 0, 11);
    CHECK(lx3(LX_SYS_FCNTL, fds[0], LX_F_GETFD, 0) & LX_FD_CLOEXEC, 12);
    long child = lx3(LX_SYS_FORK, 0, 0, 0);
    CHECK(child >= 0, 13);
    if (child == 0) {
        lx_close(fds[0]);
        const char *msg = "pipe-data";
        if (lx_write(fds[1], msg, 9) != 9)
            lx_exit_group(3);
        lx_close(fds[1]);
        lx_exit_group(42);
    }
    lx_close(fds[1]);
    struct lx_pollfd pfd = {fds[0], LX_POLLIN, 0};
    CHECK(lx3(LX_SYS_POLL, (lx_long)&pfd, 1, 5000) == 1, 14);
    CHECK(pfd.revents & LX_POLLIN, 15);
    char buf[64];
    long n = lx_read(fds[0], buf, sizeof(buf));
    CHECK(n == 9 && buf[0] == 'p' && buf[8] == 'a', 16);
    CHECK(lx_read(fds[0], buf, sizeof(buf)) == 0, 17); /* EOF */
    int st = wait_status(child);
    CHECK(W_EXITED(st) && W_CODE(st) == 42, 18);
    struct lx_stat fst;
    CHECK(lx3(LX_SYS_FSTAT, fds[0], (lx_long)&fst, 0) == 0, 19);
    CHECK((fst.st_mode & 0170000) == 0010000, 20); /* FIFO */
    CHECK(lx_sys6(LX_SYS_LSEEK, fds[0], 0, LX_SEEK_SET, 0, 0, 0) ==
          -LX_ESPIPE, 21);
    lx_close(fds[0]);
    put("LINUX-PIPE-OK\n");

    /* --- SIGPIPE: ignore -> EPIPE, handler -> both --- */
    CHECK(lx3(LX_SYS_PIPE, (lx_long)fds, 0, 0) == 0, 22);
    lx_close(fds[0]);
    install(LX_SIGPIPE, LX_SIG_IGN, 0);
    CHECK(lx_write(fds[1], "x", 1) == -LX_EPIPE, 23);
    install(LX_SIGPIPE, (void *)h_pipe, 0);
    CHECK(lx_write(fds[1], "x", 1) == -LX_EPIPE, 24);
    CHECK(g_pipe_sig == 1, 25);
    lx_close(fds[1]);
    put("LINUX-SIGPIPE-OK\n");

    /* --- fork: inherited fd offset, kill SIGTERM default --- */
    long fd = lx_openat(LX_AT_FDCWD, "/etc/motd", LX_O_RDONLY, 0);
    CHECK(fd >= 3, 26);
    char b4[4];
    CHECK(lx_read(fd, b4, 4) == 4, 27);
    child = lx3(LX_SYS_FORK, 0, 0, 0);
    CHECK(child >= 0, 28);
    if (child == 0) {
        char cb[4];
        if (lx_read(fd, cb, 4) != 4) /* shared offset: bytes 4..7 */
            lx_exit_group(3);
        lx_exit_group(cb[0] == b4[0] ? 4 : 0);
    }
    st = wait_status(child);
    CHECK(W_EXITED(st) && W_CODE(st) == 0, 29);
    /* dup/dup2/dup3/fcntl */
    long dfd = lx3(LX_SYS_DUP, fd, 0, 0);
    CHECK(dfd > fd, 30);
    CHECK(lx3(LX_SYS_DUP2, fd, 20, 0) == 20, 31);
    CHECK(lx3(LX_SYS_DUP3, fd, 21, LX_O_CLOEXEC) == 21, 32);
    CHECK(lx3(LX_SYS_FCNTL, 21, LX_F_GETFD, 0) & LX_FD_CLOEXEC, 33);
    lx_close(20); lx_close(21); lx_close((int)dfd); lx_close((int)fd);

    child = lx3(LX_SYS_FORK, 0, 0, 0);
    CHECK(child >= 0, 34);
    if (child == 0) {
        install(LX_SIGTERM, LX_SIG_DFL, 0);
        for (;;)
            lx3(LX_SYS_PAUSE, 0, 0, 0);
    }
    /* give the child a moment to reach pause */
    struct lx_timespec ts = {0, 50 * 1000 * 1000};
    lx3(LX_SYS_NANOSLEEP, (lx_long)&ts, 0, 0);
    CHECK(lx3(LX_SYS_KILL, child, LX_SIGTERM, 0) == 0, 35);
    st = wait_status(child);
    CHECK(W_SIGNALED(st) && W_SIG(st) == LX_SIGTERM, 36);
    put("LINUX-FORK-OK\n");

    /* --- SIGSEGV handler recovery via ucontext rip --- */
    child = lx3(LX_SYS_FORK, 0, 0, 0);
    CHECK(child >= 0, 37);
    if (child == 0) {
        install(LX_SIGSEGV, (void *)h_segv_recover, LX_SA_SIGINFO);
        __asm__ volatile("lea recover_label(%%rip), %0" : "=r"(g_recover_rip));
        *(volatile int *)0 = 1;
        /* Only reached if the handler failed to redirect RIP. */
        lx_sys6(LX_SYS_EXIT_GROUP, 3, 0, 0, 0, 0, 0);
        __asm__ volatile("recover_label:");
        lx_exit_group(g_segv == 1 ? 33 : 4);
    }
    st = wait_status(child);
    CHECK(W_EXITED(st) && W_CODE(st) == 33, 38);
    /* default SIGSEGV terminates with signal status */
    child = lx3(LX_SYS_FORK, 0, 0, 0);
    if (child == 0) {
        install(LX_SIGSEGV, LX_SIG_DFL, 0);
        *(volatile int *)0 = 1;
        lx_exit_group(3);
    }
    st = wait_status(child);
    CHECK(W_SIGNALED(st) && W_SIG(st) == LX_SIGSEGV, 39);
    put("LINUX-SIGSEGV-OK\n");

    /* --- nanosleep interrupted by signal (EINTR) --- */
    CHECK(lx3(LX_SYS_PIPE, (lx_long)fds, 0, 0) == 0, 40);
    child = lx3(LX_SYS_FORK, 0, 0, 0);
    if (child == 0) {
        install(LX_SIGUSR1, (void *)h_usr1, 0);
        lx_write(fds[1], "r", 1);
        struct lx_timespec big = {5, 0};
        long r = lx3(LX_SYS_NANOSLEEP, (lx_long)&big, 0, 0);
        lx_exit_group(r == -LX_EINTR && g_usr1 >= 1 ? 44 : 5);
    }
    lx_close(fds[1]);
    CHECK(lx_read(fds[0], buf, 1) == 1, 41);
    struct lx_timespec ts2 = {0, 50 * 1000 * 1000};
    lx3(LX_SYS_NANOSLEEP, (lx_long)&ts2, 0, 0);
    CHECK(lx3(LX_SYS_KILL, child, LX_SIGUSR1, 0) == 0, 42);
    st = wait_status(child);
    CHECK(W_EXITED(st) && W_CODE(st) == 44, 43);
    lx_close(fds[0]);
    put("LINUX-EINTR-OK\n");

    /* --- clone thread + futex + TLS + clear_tid join --- */
    void *stack = (void *)lx_mmap(0, 65536, LX_PROT_READ | LX_PROT_WRITE,
                                  LX_MAP_PRIVATE | LX_MAP_ANONYMOUS,
                                  -1, 0);
    CHECK((long)stack > 0, 44);
    struct tls_block tb;
    tb.self = &tb;
    tb.value = 0x77;
    int ptid = 0, ctid = 0;
    g_counter = 0;
    unsigned long flags = LX_CLONE_VM | LX_CLONE_FS | LX_CLONE_SIGHAND |
                          LX_CLONE_THREAD | LX_CLONE_SETTLS |
                          LX_CLONE_PARENT_SETTID |
                          LX_CLONE_CHILD_SETTID |
                          LX_CLONE_CHILD_CLEARTID;
    long tid = lx_clone_thread((void *)thread_fn, 0,
                               (char *)stack + 65536, flags,
                               &ptid, &ctid, &tb);
    CHECK(tid > 0 && ptid == (int)tid && ctid == (int)tid, 45);
    /* futex wait for the counter, with a bounded timeout loop */
    int spins = 0;
    while (g_counter == 0 && spins < 200) {
        struct lx_timespec to = {0, 100 * 1000 * 1000};
        lx_sys6(LX_SYS_FUTEX, (lx_long)&g_counter,
                LX_FUTEX_WAIT | LX_FUTEX_PRIVATE, 0, (lx_long)&to, 0, 0);
        spins++;
    }
    CHECK(g_counter == 42, 46);
    spins = 0;
    while (ctid != 0 && spins < 200) {
        struct lx_timespec to = {0, 100 * 1000 * 1000};
        lx_sys6(LX_SYS_FUTEX, (lx_long)&ctid,
                LX_FUTEX_WAIT | LX_FUTEX_PRIVATE, (int)tid,
                (lx_long)&to, 0, 0);
        spins++;
    }
    CHECK(ctid == 0, 47);
    CHECK(g_thread_tid_ok, 48);
    CHECK(tb.value == 0x78, 49);
    put("LINUX-CLONE-FUTEX-OK\n");

    /* --- getdents64, fstat, ioctl, mmap file, mprotect --- */
    long dfd2 = lx_openat(LX_AT_FDCWD, "/bin",
                          LX_O_RDONLY | LX_O_DIRECTORY, 0);
    CHECK(dfd2 >= 0, 50);
    char dents[4096];
    long dn = lx3(LX_SYS_GETDENTS64, dfd2, (lx_long)dents,
                  sizeof(dents));
    CHECK(dn > 0, 51);
    int found_hello = 0, found_posix = 0;
    for (long off = 0; off < dn;) {
        unsigned short reclen =
            *(unsigned short *)(dents + off + 16);
        const char *name = dents + off + 19;
        if (seq(name, "linux-hello")) found_hello = 1;
        if (seq(name, "linux-posix")) found_posix = 1;
        if (reclen == 0) break;
        off += reclen;
    }
    CHECK(found_hello && found_posix, 52);
    lx_close((int)dfd2);

    fd = lx_openat(LX_AT_FDCWD, "/etc/motd", LX_O_RDONLY, 0);
    CHECK(fd >= 0, 53);
    CHECK(lx3(LX_SYS_FSTAT, fd, (lx_long)&fst, 0) == 0 &&
          fst.st_size > 4, 54);
    void *mapped = (void *)lx_mmap(0, 4096, LX_PROT_READ,
                                   LX_MAP_PRIVATE, fd, 0);
    CHECK((long)mapped > 0, 55);
    CHECK(((char *)mapped)[0] == b4[0], 56);
    lx_munmap(mapped, 4096);
    lx_close((int)fd);

    struct { unsigned short row, col, x, y; } ws;
    CHECK(lx3(LX_SYS_IOCTL, 1, LX_TIOCGWINSZ, (lx_long)&ws) == 0, 57);
    CHECK(ws.col == 80 && ws.row == 24, 58);

    void *page = (void *)lx_mmap(0, 4096, LX_PROT_READ | LX_PROT_WRITE,
                                 LX_MAP_PRIVATE | LX_MAP_ANONYMOUS,
                                 -1, 0);
    CHECK((long)page > 0, 59);
    *(volatile int *)page = 1234;
    CHECK(lx3(LX_SYS_MPROTECT, (lx_long)page, 4096, LX_PROT_NONE) == 0,
          60);
    child = lx3(LX_SYS_FORK, 0, 0, 0);
    if (child == 0) {
        install(LX_SIGSEGV, LX_SIG_DFL, 0);
        volatile int v = *(volatile int *)page;
        lx_exit_group(v == 1234 ? 0 : 3);
    }
    st = wait_status(child);
    CHECK(W_SIGNALED(st) && W_SIG(st) == LX_SIGSEGV, 61);
    CHECK(lx3(LX_SYS_MPROTECT, (lx_long)page, 4096,
              LX_PROT_READ | LX_PROT_WRITE) == 0, 62);
    CHECK(*(volatile int *)page == 1234, 63);
    put("LINUX-DIRENT-MPROTECT-OK\n");

    /* --- honest negatives --- */
    { /* socket exists (track D): AF_INET stream opens, bad
       family is EAFNOSUPPORT, never fake ENOSYS/success */
        lx_long sfd = lx3(LX_SYS_SOCKET, 2, 1, 0);
        CHECK(sfd >= 0, 64);
        lx_close(sfd);
        CHECK(lx3(LX_SYS_SOCKET, 99, 1, 0) == -97, 64);
    }
    /* M12: execve exists; a missing target is ENOENT and the
     * process survives (full execve proof in linux-m12). */
    CHECK(lx_sys6(LX_SYS_EXECVE, (lx_long)"/bin/non-esiste", 0, 0,
                  0, 0, 0) == -2 /* ENOENT */, 65);
    CHECK(lx3(999, 0, 0, 0) == -LX_ENOSYS, 66);
    CHECK(lx3(LX_SYS_CLONE, LX_CLONE_FILES, 0, 0) == -LX_ENOSYS, 67);

    /* --- review regressions: SIGKILL a child blocked in a pipe
     * read (in-kernel): it must die by signal at a safe boundary
     * and the fs must stay usable afterwards (no wedged mutex).
     * Futex value mismatch is EAGAIN, wake with no waiter is 0. */
    CHECK(lx3(LX_SYS_PIPE, (lx_long)fds, 0, 0) == 0, 68);
    child = lx3(LX_SYS_FORK, 0, 0, 0);
    CHECK(child >= 0, 69);
    if (child == 0) {
        lx_close(fds[1]);
        char cb[4];
        lx_read(fds[0], cb, 4); /* blocks: no writer data */
        lx_exit_group(3);
    }
    lx_close(fds[0]);
    {
        struct lx_timespec ts3 = {0, 50 * 1000 * 1000};
        lx3(LX_SYS_NANOSLEEP, (lx_long)&ts3, 0, 0);
    }
    CHECK(lx3(LX_SYS_KILL, child, LX_SIGKILL, 0) == 0, 70);
    st = wait_status(child);
    CHECK(W_SIGNALED(st) && W_SIG(st) == LX_SIGKILL, 71);
    lx_close(fds[1]);
    fd = lx_openat(LX_AT_FDCWD, "/etc/motd", LX_O_RDONLY, 0);
    CHECK(fd >= 0 && lx_read(fd, b4, 4) == 4, 72);
    lx_close((int)fd);
    {
        static volatile int fx = 7;
        CHECK(lx_sys6(LX_SYS_FUTEX, (lx_long)&fx,
                      LX_FUTEX_WAIT | LX_FUTEX_PRIVATE, 0, 0, 0, 0) ==
              -LX_EAGAIN, 73);
        CHECK(lx_sys6(LX_SYS_FUTEX, (lx_long)&fx,
                      LX_FUTEX_WAKE | LX_FUTEX_PRIVATE, 1, 0, 0, 0) ==
              0, 74);
    }
    put("LINUX-REVIEW-SIG-FUTEX-OK\n");
    /* Review: pread/mmap through a write-only fd must fail;
     * CLOCK_REALTIME must return a plausible epoch. */
    /* Mode 0644, not 0: with mode 0 the file persists on the
     * disk with perms 000 and every later boot of the same
     * disk fails here with EACCES (found by swarm track E
     * reboot-persistence testing). */
    fd = lx_openat(LX_AT_FDCWD, "/home/pread-probe",
                   LX_O_WRONLY | LX_O_CREAT, 0644);
    CHECK(fd >= 0, 75);
    CHECK(lx_write(fd, "secret", 6) == 6, 76);
    {
        long rc = lx_sys6(LX_SYS_PREAD64, fd, (lx_long)buf, 6, 0, 0, 0);
        if (rc != -9 /* EBADF */) {
            char msg[24] = "PREAD-RC ";
            int i = 9;
            long v = rc;
            if (v < 0) { msg[i++] = '-'; v = -v; }
            if (v >= 10) msg[i++] = (char)('0' + v / 10);
            msg[i++] = (char)('0' + v % 10);
            msg[i++] = '\n';
            lx_write(1, msg, (lx_ulong)i);
            fail(77);
        }
    }
    {
        long m = lx_mmap(0, 4096, LX_PROT_READ, LX_MAP_PRIVATE,
                         fd, 0);
        CHECK(m < 0 && m > -4096, 78);
    }
    lx_close((int)fd);
    {
        struct lx_timespec rt = {0, 0};
        CHECK(lx_clock_gettime(0, &rt) == 0 &&
              rt.tv_sec > 1700000000L, 79);
    }
    put("LINUX-REVIEW-PREAD-CLOCK-OK\n");
    put("LINUX-POSIX-APP-OK\n");
    lx_exit_group(11);
}
