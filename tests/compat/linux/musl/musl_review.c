/* musl-review: static musl, permanent regressions for the M13
 * review findings (H1 fd-table races, M1 rlimits, M2 itimer,
 * M3 MAP_FIXED, LOW syscall edges). Exit 38; the itimer-exec
 * target mode exits 46. */
#define _GNU_SOURCE
#include "musl_common.h"
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/wait.h>

extern char **environ;
static volatile sig_atomic_t got_alrm;
static void on_alrm(int sig) { (void)sig; got_alrm++; }
static char robust_head[24];

static int exact_pread(int fd)
{
    char buf[10] = {0};
    return pread(fd, buf, 9, 0) == 9 &&
           memcmp(buf, "Benvenuto", 9) == 0;
}

/* ---- H1: CLONE_FILES churn ---- */
#define CHURN_THREADS 4
static pthread_mutex_t reg_lock = PTHREAD_MUTEX_INITIALIZER;
static int active_fds[64];
static volatile int churn_stop;
static volatile int churn_fail;

static int register_fd(int fd)
{
    int ok = 1;
    pthread_mutex_lock(&reg_lock);
    for (int i = 0; i < 64; i++) {
        if (active_fds[i] == fd)
            ok = 0; /* same slot handed to two live opens */
        if (active_fds[i] == 0) {
            active_fds[i] = fd;
            break;
        }
    }
    pthread_mutex_unlock(&reg_lock);
    return ok;
}
static void unregister_fd(int fd)
{
    pthread_mutex_lock(&reg_lock);
    for (int i = 0; i < 64; i++)
        if (active_fds[i] == fd)
            active_fds[i] = 0;
    pthread_mutex_unlock(&reg_lock);
}

static void *churn(void *arg)
{
    long tid = (long)arg;
    int target = 20 + (int)tid; /* own dup2 target slot */
    for (int i = 0; i < 300 && !churn_stop; i++) {
        int fd = open("/etc/motd", O_RDONLY | O_CLOEXEC);
        if (fd < 3 || !register_fd(fd) || !exact_pread(fd)) {
            churn_fail = 1;
            if (fd >= 3) {
                unregister_fd(fd);
                close(fd);
            }
            return NULL;
        }
        int d = dup(fd);
        if (d < 3 || !register_fd(d) || !exact_pread(d))
            churn_fail = 1;
        if (dup2(fd, target) != target || !exact_pread(target))
            churn_fail = 1;
        close(target);
        if (d >= 3) {
            unregister_fd(d);
            close(d);
        }
        unregister_fd(fd);
        close(fd);
        if (churn_fail)
            return NULL;
    }
    return NULL;
}

static int itimer_exec_target(void)
{
    musl_app_name = "musl-review-exec";
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_alrm;
    CHECK(sigaction(SIGALRM, &sa, NULL) == 0, 200);
    struct itimerval it;
    CHECK(getitimer(ITIMER_REAL, &it) == 0, 201);
    CHECK(it.it_value.tv_sec == 0 && it.it_value.tv_usec == 0 &&
          it.it_interval.tv_sec == 0 &&
          it.it_interval.tv_usec == 0, 202); /* disarmed by exec */
    void *head = (void *)1;
    size_t len = 99;
    CHECK(syscall(SYS_get_robust_list, 0, &head, &len) == 0 &&
          head == NULL && len == 0, 203); /* robust cleared */
    struct timespec ts = {1, 300 * 1000 * 1000};
    nanosleep(&ts, NULL);
    CHECK(got_alrm == 0, 204); /* alarm(1) before exec: no SIGALRM */
    printf("MUSL-REVIEW-EXEC-OK\n");
    fflush(stdout);
    return 46;
}

int main(int argc, char **argv)
{
    musl_app_name = "musl-review";
    if (argc > 1 && strcmp(argv[1], "itimer-exec-target") == 0)
        return itimer_exec_target();

    /* dup refcount: closing the dup must not free the original
     * open file, and vice versa. */
    int fd = open("/etc/motd", O_RDONLY);
    CHECK(fd >= 3, 1);
    int d = dup(fd);
    CHECK(d >= 3 && d != fd, 2);
    CHECK(close(d) == 0 && exact_pread(fd), 3);
    d = dup(fd);
    CHECK(d >= 3 && close(fd) == 0 && exact_pread(d), 4);
    CHECK(close(d) == 0, 5);
    /* O_NOCTTY accepted (no controlling terminal exists). */
    fd = open("/etc/motd", O_RDONLY | O_NOCTTY);
    CHECK(fd >= 3 && exact_pread(fd) && close(fd) == 0, 6);

    /* ---- M1: RLIMIT_NOFILE on dup2/dup3/F_DUPFD ---- */
    struct rlimit rl;
    CHECK(getrlimit(RLIMIT_NOFILE, &rl) == 0, 10);
    struct rlimit low = {5, rl.rlim_max};
    CHECK(setrlimit(RLIMIT_NOFILE, &low) == 0, 11);
    int f1 = open("/etc/motd", O_RDONLY);
    int f2 = open("/etc/motd", O_RDONLY);
    CHECK(f1 == 3 && f2 == 4, 12);
    errno = 0;
    CHECK(dup2(0, 5) == -1 && errno == EBADF, 13);
    errno = 0;
    CHECK(syscall(SYS_dup3, 0, 6, 0) == -1 && errno == EBADF, 14);
    errno = 0;
    CHECK(fcntl(0, F_DUPFD, 5) == -1 && errno == EINVAL, 15);
    errno = 0;
    CHECK(fcntl(0, F_DUPFD_CLOEXEC, 5) == -1 && errno == EINVAL,
          16);
    CHECK(dup2(0, 4) == 4, 17); /* below the limit still works */
    close(f1);
    close(4);
    CHECK(setrlimit(RLIMIT_NOFILE, &rl) == 0, 18);

    /* ---- M1: RLIMIT_AS on mremap grow and brk ---- */
    struct rlimit as;
    CHECK(getrlimit(RLIMIT_AS, &as) == 0, 20);
    char *mem = mmap(NULL, 512 * 1024, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(mem != MAP_FAILED, 21);
    mem[0] = 'a';
    struct rlimit as_low = {1024 * 1024, as.rlim_max};
    CHECK(setrlimit(RLIMIT_AS, &as_low) == 0, 22);
    errno = 0;
    void *grown = mremap(mem, 512 * 1024, 2 * 1024 * 1024,
                         MREMAP_MAYMOVE);
    int mremap_errno = errno;
    long brk_cur = syscall(SYS_brk, 0);
    long brk_grown = syscall(SYS_brk, brk_cur + 2 * 1024 * 1024);
    CHECK(setrlimit(RLIMIT_AS, &as) == 0, 23);
    CHECK(grown == MAP_FAILED && mremap_errno == ENOMEM, 24);
    CHECK(brk_grown == brk_cur, 25); /* brk failure returns old */
    CHECK(mem[0] == 'a' && munmap(mem, 512 * 1024) == 0, 26);

    /* ---- M3: MAP_FIXED high must not poison plain mmap ---- */
    void *fixed = mmap((void *)0x780000000000ULL, 4096,
                       PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
                       -1, 0);
    CHECK(fixed == (void *)0x780000000000ULL, 30);
    ((char *)fixed)[0] = 'z';
    CHECK(munmap(fixed, 4096) == 0, 31);
    char *plain = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(plain != MAP_FAILED &&
          (unsigned long)plain < 0x780000000000ULL, 32);
    plain[0] = 'p';
    CHECK(plain[0] == 'p' && munmap(plain, 4096) == 0, 33);

    /* ---- readv/writev exact through a pipe ---- */
    int pfds[2];
    CHECK(pipe(pfds) == 0, 40);
    struct iovec wv[2] = {{"hello-", 6}, {"world", 5}};
    CHECK(writev(pfds[1], wv, 2) == 11, 41);
    char rbuf[16] = {0};
    struct iovec rv[2] = {{rbuf, 5}, {rbuf + 5, 6}};
    CHECK(readv(pfds[0], rv, 2) == 11 &&
          memcmp(rbuf, "hello-world", 11) == 0, 42);
    close(pfds[0]);
    close(pfds[1]);

    /* ---- LOW: getcpu tcache, affinity size/mask, clocks ---- */
    unsigned cpu = 99, node = 99;
    errno = 0;
    CHECK(syscall(SYS_getcpu, &cpu, &node, (void *)1) == -1 &&
          errno == EINVAL, 50);
    unsigned long mask[16];
    memset(mask, 0, sizeof(mask));
    mask[0] = 3; /* CPU0+CPU1: cannot be honoured */
    errno = 0;
    CHECK(syscall(SYS_sched_setaffinity, 0, sizeof(mask), mask) ==
              -1 && errno == EINVAL, 51);
    mask[0] = 1;
    errno = 0;
    CHECK(syscall(SYS_sched_setaffinity, 0, 4, mask) == -1 &&
          errno == EINVAL, 52);
    CHECK(syscall(SYS_sched_setaffinity, 0, sizeof(mask), mask) ==
              0, 53);
    ((char *)mask)[100] = 1; /* CPU >= 64 named */
    errno = 0;
    CHECK(syscall(SYS_sched_setaffinity, 0, sizeof(mask), mask) ==
              -1 && errno == EINVAL, 54);
    struct timespec ts;
    CHECK(clock_gettime(CLOCK_REALTIME_COARSE, &ts) == 0 &&
          ts.tv_sec > 1700000000 && ts.tv_nsec == 0, 55);
    struct timespec mono, boot;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &mono) == 0 &&
          clock_gettime(CLOCK_BOOTTIME, &boot) == 0 &&
          boot.tv_sec >= mono.tv_sec, 56);
    CHECK(clock_gettime(CLOCK_MONOTONIC_COARSE, &ts) == 0, 57);
    /* Anchored realtime: honest 10 ms PIT grain. */
    CHECK(clock_getres(CLOCK_REALTIME, &ts) == 0 &&
          ts.tv_sec == 0 && ts.tv_nsec == 10000000, 58);

    /* ---- M2/LOW: itimer values, negative tv, alarm prev ---- */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_alrm;
    CHECK(sigaction(SIGALRM, &sa, NULL) == 0, 60);
    struct itimerval it = {{0, 200000}, {0, 200000}};
    CHECK(setitimer(ITIMER_REAL, &it, NULL) == 0, 61);
    struct itimerval got;
    CHECK(getitimer(ITIMER_REAL, &got) == 0, 62);
    CHECK(got.it_interval.tv_sec == 0 &&
          got.it_interval.tv_usec == 200000, 63);
    CHECK(got.it_value.tv_sec == 0 && got.it_value.tv_usec > 0 &&
          got.it_value.tv_usec <= 200000, 64);
    CHECK(alarm(0) == 1, 65); /* previous, rounded up */
    struct itimerval neg = {{0, 0}, {-1, 0}};
    errno = 0;
    CHECK(setitimer(ITIMER_REAL, &neg, NULL) == -1 &&
          errno == EINVAL, 66);
    struct itimerval neg2 = {{0, -5}, {1, 0}};
    errno = 0;
    CHECK(setitimer(ITIMER_REAL, &neg2, NULL) == -1 &&
          errno == EINVAL, 67);
    CHECK(getitimer(ITIMER_REAL, &got) == 0 &&
          got.it_value.tv_sec == 0 && got.it_value.tv_usec == 0,
          68); /* failed setitimer armed nothing */

    /* nanosleep overflow saturates: interrupted by SIGALRM,
     * never wraps to a short sleep that returns 0. */
    got_alrm = 0;
    struct itimerval soon = {{0, 0}, {0, 50000}};
    CHECK(setitimer(ITIMER_REAL, &soon, NULL) == 0, 70);
    struct timespec huge = {(time_t)1 << 50, 0};
    errno = 0;
    CHECK(nanosleep(&huge, NULL) == -1 && errno == EINTR, 71);
    struct timespec w = {0, 50 * 1000 * 1000};
    nanosleep(&w, NULL);
    CHECK(got_alrm >= 1, 72);

    /* ---- M2: fork child itimer disarmed ---- */
    CHECK(alarm(5) == 0, 80);
    pid_t pid = fork();
    CHECK(pid >= 0, 81);
    if (pid == 0) {
        struct itimerval cit;
        if (getitimer(ITIMER_REAL, &cit) != 0)
            _exit(90);
        _exit(cit.it_value.tv_sec == 0 &&
                      cit.it_value.tv_usec == 0
                  ? 21
                  : 91);
    }
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid &&
          WIFEXITED(status) && WEXITSTATUS(status) == 21, 82);
    CHECK(alarm(0) == 5, 83);

    /* ---- M2: alarm + robust do not survive execve ---- */
    pid = fork();
    CHECK(pid >= 0, 84);
    if (pid == 0) {
        syscall(SYS_set_robust_list, robust_head, 24);
        alarm(1);
        char *args[] = {"musl-review", "itimer-exec-target", NULL};
        execve("/bin/musl-review", args, environ);
        _exit(98);
    }
    CHECK(waitpid(pid, &status, 0) == pid &&
          WIFEXITED(status) && WEXITSTATUS(status) == 46, 85);

    /* ---- LOW: get_robust_list of another task ---- */
    int ready[2];
    CHECK(pipe(ready) == 0, 90);
    pid = fork();
    CHECK(pid >= 0, 91);
    if (pid == 0) {
        syscall(SYS_set_robust_list, robust_head, 24);
        char c = 'r';
        if (write(ready[1], &c, 1) != 1)
            _exit(92);
        for (;;) {
            struct timespec s = {1, 0};
            nanosleep(&s, NULL);
        }
    }
    close(ready[1]);
    char c = 0;
    CHECK(read(ready[0], &c, 1) == 1 && c == 'r', 92);
    close(ready[0]);
    void *head = NULL;
    size_t len = 0;
    CHECK(syscall(SYS_get_robust_list, pid, &head, &len) == 0 &&
          head == robust_head && len == 24, 93);
    errno = 0;
    CHECK(syscall(SYS_get_robust_list, 99999, &head, &len) == -1 &&
          errno == ESRCH, 94);
    CHECK(kill(pid, SIGKILL) == 0, 95);
    CHECK(waitpid(pid, &status, 0) == pid, 96);

    /* ---- LOW: clone SETTID bad pointer, no child created ---- */
    char *stack = mmap(NULL, 65536, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(stack != MAP_FAILED, 100);
    errno = 0;
    long rc = syscall(SYS_clone,
                      0x100 | 0x10000 | 0x100000 /* VM|THREAD|
                                                    PARENT_SETTID */,
                      stack + 65536, (void *)0x1000, NULL, NULL);
    CHECK(rc == -1 && errno == EFAULT, 101);
    errno = 0;
    rc = syscall(SYS_clone, 0x100000 | 17 /* PARENT_SETTID|SIGCHLD */,
                 NULL, (void *)0x1000, NULL, NULL);
    CHECK(rc == -1 && errno == EFAULT, 102);
    errno = 0;
    CHECK(waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD,
          103); /* no fork child was created */
    munmap(stack, 65536);

    /* ---- H1: churn + fork during churn + leak rounds ---- */
    pthread_t th[CHURN_THREADS];
    churn_stop = 0;
    churn_fail = 0;
    for (long i = 0; i < CHURN_THREADS; i++)
        CHECK(pthread_create(&th[i], NULL, churn, (void *)i) == 0,
              110);
    for (int i = 0; i < 16; i++) {
        pid = fork();
        CHECK(pid >= 0, 111);
        if (pid == 0) {
            int cfd = open("/etc/motd", O_RDONLY);
            _exit(cfd >= 3 && exact_pread(cfd) ? 0 : 93);
        }
        CHECK(waitpid(pid, &status, 0) == pid &&
              WIFEXITED(status) && WEXITSTATUS(status) == 0, 112);
    }
    churn_stop = 1;
    for (int i = 0; i < CHURN_THREADS; i++)
        CHECK(pthread_join(th[i], NULL) == 0, 113);
    CHECK(!churn_fail, 114);
    /* Leak check: fill the whole table twice; a leaked slot or
     * open-file reference fails the second round. */
    for (int round = 0; round < 2; round++) {
        int fds[29];
        for (int i = 0; i < 29; i++) {
            fds[i] = open("/etc/motd", O_RDONLY);
            CHECK(fds[i] == 3 + i, 115);
        }
        errno = 0;
        CHECK(open("/etc/motd", O_RDONLY) == -1 && errno == EMFILE,
              116);
        for (int i = 0; i < 29; i++)
            CHECK(close(fds[i]) == 0, 117);
    }

    printf("MUSL-REVIEW-OK\n");
    return 38;
}
