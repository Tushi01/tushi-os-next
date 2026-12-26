/* musl-jobctl: M16 process groups/session, job-control
 * stop/cont, kill/wait by group, tty foreground + SIGTTIN/
 * SIGTTOU, POSIX shm + MAP_SHARED file + process-shared futex
 * and pthread mutex. Exit 54, marker MUSL-JOBCTL-OK. */
#define _GNU_SOURCE
#include "musl_common.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stddef.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_flag;

static void on_flag(int sig)
{
    (void)sig;
    g_flag = 1;
}

static void child_sleep(void)
{
    for (;;) {
        struct timespec ts = {10, 0};
        nanosleep(&ts, NULL);
    }
}

static int read_full(int fd, void *buf, size_t len)
{
    size_t done = 0;
    while (done < len) {
        ssize_t n = read(fd, (char *)buf + done, len - done);
        if (n <= 0)
            return -1;
        done += (size_t)n;
    }
    return 0;
}

/* Fork a child that puts itself in its own process group,
 * reports readiness on a pipe, then sleeps. */
static pid_t fork_own_group(int *ready_fd)
{
    int p[2];
    if (pipe(p) != 0)
        return -1;
    pid_t pid = fork();
    if (pid == 0) {
        close(p[0]);
        if (setpgid(0, 0) != 0)
            _exit(90);
        char c = 'R';
        if (write(p[1], &c, 1) != 1)
            _exit(91);
        child_sleep();
        _exit(92);
    }
    close(p[1]);
    char c = 0;
    if (pid < 0 || read_full(p[0], &c, 1) != 0 || c != 'R')
        return -1;
    close(p[0]);
    if (ready_fd)
        *ready_fd = -1;
    return pid;
}

struct shm_layout {
    volatile int futex_word;
    volatile int counter;
    pthread_mutex_t mutex;
    char msg[64];
};

int main(int argc, char **argv)
{
    musl_app_name = "musl-jobctl";
    if (argc > 1 && strcmp(argv[1], "exec-child") == 0) {
        /* Re-exec'd child for the parent-setpgid EACCES check:
         * announce on inherited stdout pipe fd 3, then sleep. */
        char c = 'E';
        if (write(3, &c, 1) != 1)
            _exit(93);
        child_sleep();
        return 94;
    }
    int status = 0;
    pid_t self = getpid();

    /* Own group/session as init-spawned process. */
    CHECK(getpgrp() == self, 1);
    CHECK(getpgid(0) == self, 2);
    CHECK(getsid(0) == self, 3);
    CHECK(setsid() == -1 && errno == EPERM, 4); /* group leader */
    CHECK(setpgid(0, 0) == -1 && errno == EPERM, 5);
    CHECK(getpgid(99999) == -1 && errno == ESRCH, 6);
    CHECK(getsid(99999) == -1 && errno == ESRCH, 7);
    CHECK(setpgid(99999, 0) == -1 && errno == ESRCH, 8);
    CHECK(setpgid(0, -1) == -1 && errno == EINVAL, 9);
    CHECK(kill(-99999, SIGTERM) == -1 && errno == ESRCH, 10);
    CHECK(kill(0, 0) == 0, 11); /* probe own group */
    {
        /* Broadcast probe needs another live process: in the
         * self-test we may be the only user process. */
        pid_t probe = fork();
        CHECK(probe >= 0, 12);
        if (probe == 0)
            child_sleep();
        CHECK(kill(-1, 0) == 0, 12);
        CHECK(kill(probe, SIGKILL) == 0, 12);
        CHECK(waitpid(probe, &status, 0) == probe, 12);
    }
    CHECK(waitpid(-99999, &status, WNOHANG) == -1 &&
          errno == ECHILD, 13);

    /* Stop/cont with WUNTRACED/WCONTINUED, group kill. */
    pid_t a = fork_own_group(NULL);
    CHECK(a > 0, 14);
    CHECK(getpgid(a) == a, 15);
    CHECK(getsid(a) == self, 16);
    CHECK(waitpid(a, &status, WNOHANG | WUNTRACED) == 0, 17);
    CHECK(kill(a, SIGSTOP) == 0, 18);
    CHECK(waitpid(a, &status, WUNTRACED) == a &&
          WIFSTOPPED(status) && WSTOPSIG(status) == SIGSTOP, 19);
    CHECK(waitpid(a, &status, WNOHANG | WUNTRACED) == 0, 20);
    CHECK(kill(a, SIGCONT) == 0, 21);
    CHECK(waitpid(a, &status, WCONTINUED) == a &&
          WIFCONTINUED(status), 22);
    CHECK(waitpid(a, &status, WNOHANG | WCONTINUED) == 0, 23);
    CHECK(kill(-a, SIGTSTP) == 0, 24); /* negative pgid kill */
    CHECK(waitpid(a, &status, WUNTRACED) == a &&
          WIFSTOPPED(status) && WSTOPSIG(status) == SIGTSTP, 25);
    CHECK(kill(-a, SIGKILL) == 0, 26); /* kill stopped process */
    CHECK(waitpid(a, &status, 0) == a && WIFSIGNALED(status) &&
          WTERMSIG(status) == SIGKILL, 27);

    /* SIGTSTP with handler: delivered, no stop. */
    {
        int p[2];
        CHECK(pipe(p) == 0, 28);
        pid_t b = fork();
        CHECK(b >= 0, 29);
        if (b == 0) {
            close(p[0]);
            struct sigaction sa;
            memset(&sa, 0, sizeof(sa));
            sa.sa_handler = on_flag;
            if (sigaction(SIGTSTP, &sa, NULL) != 0)
                _exit(90);
            char c = 'R';
            if (write(p[1], &c, 1) != 1)
                _exit(91);
            while (!g_flag) {
                struct timespec ts = {0, 10000000};
                nanosleep(&ts, NULL);
            }
            _exit(21);
        }
        close(p[1]);
        char c;
        CHECK(read_full(p[0], &c, 1) == 0, 30);
        close(p[0]);
        CHECK(kill(b, SIGTSTP) == 0, 31);
        CHECK(waitpid(b, &status, WUNTRACED) == b &&
              WIFEXITED(status) && WEXITSTATUS(status) == 21, 32);
    }

    /* SIGTSTP ignored: no stop, child exits normally. */
    {
        int p[2];
        CHECK(pipe(p) == 0, 33);
        pid_t cpid = fork();
        CHECK(cpid >= 0, 34);
        if (cpid == 0) {
            close(p[0]);
            if (signal(SIGTSTP, SIG_IGN) == SIG_ERR)
                _exit(90);
            char c = 'R';
            if (write(p[1], &c, 1) != 1)
                _exit(91);
            struct timespec ts = {0, 200000000};
            nanosleep(&ts, NULL);
            _exit(22);
        }
        close(p[1]);
        char c;
        CHECK(read_full(p[0], &c, 1) == 0, 35);
        close(p[0]);
        CHECK(kill(cpid, SIGTSTP) == 0, 36);
        CHECK(waitpid(cpid, &status, WUNTRACED) == cpid &&
              WIFEXITED(status) && WEXITSTATUS(status) == 22, 37);
    }

    /* SIGTSTP blocked, then unblocked: stops on unblock. */
    {
        int p[2];
        CHECK(pipe(p) == 0, 38);
        pid_t d = fork();
        CHECK(d >= 0, 39);
        if (d == 0) {
            close(p[0]);
            sigset_t set;
            sigemptyset(&set);
            sigaddset(&set, SIGTSTP);
            if (sigprocmask(SIG_BLOCK, &set, NULL) != 0)
                _exit(90);
            char c = 'R';
            if (write(p[1], &c, 1) != 1)
                _exit(91);
            struct timespec ts = {0, 200000000};
            nanosleep(&ts, NULL); /* parent sends SIGTSTP */
            sigset_t pend;
            if (sigpending(&pend) != 0 ||
                !sigismember(&pend, SIGTSTP))
                _exit(92);
            if (sigprocmask(SIG_UNBLOCK, &set, NULL) != 0)
                _exit(93);
            _exit(23); /* reached only after SIGCONT */
        }
        close(p[1]);
        char c;
        CHECK(read_full(p[0], &c, 1) == 0, 40);
        close(p[0]);
        CHECK(kill(d, SIGTSTP) == 0, 41);
        CHECK(waitpid(d, &status, WUNTRACED) == d &&
              WIFSTOPPED(status) && WSTOPSIG(status) == SIGTSTP,
              42);
        CHECK(kill(d, SIGCONT) == 0, 43);
        CHECK(waitpid(d, &status, 0) == d && WIFEXITED(status) &&
              WEXITSTATUS(status) == 23, 44);
    }

    /* SIGCONT handler runs on resume. */
    {
        int p[2];
        CHECK(pipe(p) == 0, 45);
        pid_t e = fork();
        CHECK(e >= 0, 46);
        if (e == 0) {
            close(p[0]);
            struct sigaction sa;
            memset(&sa, 0, sizeof(sa));
            sa.sa_handler = on_flag;
            if (sigaction(SIGCONT, &sa, NULL) != 0)
                _exit(90);
            char c = 'R';
            if (write(p[1], &c, 1) != 1)
                _exit(91);
            while (!g_flag) {
                struct timespec ts = {0, 10000000};
                nanosleep(&ts, NULL);
            }
            _exit(28);
        }
        close(p[1]);
        char c;
        CHECK(read_full(p[0], &c, 1) == 0, 47);
        close(p[0]);
        CHECK(kill(e, SIGSTOP) == 0, 48);
        CHECK(waitpid(e, &status, WUNTRACED) == e &&
              WIFSTOPPED(status), 49);
        CHECK(kill(e, SIGCONT) == 0, 50);
        CHECK(waitpid(e, &status, 0) == e && WIFEXITED(status) &&
              WEXITSTATUS(status) == 28, 51);
    }

    /* Parent setpgid on fork child, move between groups. */
    {
        pid_t f = fork();
        CHECK(f >= 0, 52);
        if (f == 0)
            child_sleep();
        CHECK(setpgid(f, f) == 0, 53);
        CHECK(getpgid(f) == f, 54);
        CHECK(setpgid(f, getpgrp()) == 0, 55);
        CHECK(getpgid(f) == getpgrp(), 56);
        /* waitpid(0): children in caller's group. */
        CHECK(kill(f, SIGSTOP) == 0, 57);
        CHECK(waitpid(0, &status, WUNTRACED) == f &&
              WIFSTOPPED(status), 58);
        CHECK(kill(f, SIGKILL) == 0, 59);
        CHECK(waitpid(f, &status, 0) == f && WIFSIGNALED(status),
              60);
    }

    /* Parent setpgid after child exec: EACCES. */
    {
        int p[2];
        CHECK(pipe(p) == 0, 61);
        pid_t g = fork();
        CHECK(g >= 0, 62);
        if (g == 0) {
            close(p[0]);
            if (dup2(p[1], 3) < 0)
                _exit(90);
            char *args[] = {"musl-jobctl", "exec-child", NULL};
            execve("/bin/musl-jobctl", args, environ);
            _exit(91);
        }
        close(p[1]);
        char c;
        CHECK(read_full(p[0], &c, 1) == 0 && c == 'E', 63);
        close(p[0]);
        CHECK(setpgid(g, g) == -1 && errno == EACCES, 64);
        CHECK(kill(g, SIGKILL) == 0, 65);
        CHECK(waitpid(g, &status, 0) == g, 66);
    }

    /* setsid child: new session, parent cannot move it. */
    {
        int p[2];
        CHECK(pipe(p) == 0, 67);
        pid_t h = fork();
        CHECK(h >= 0, 68);
        if (h == 0) {
            close(p[0]);
            if (setsid() != getpid())
                _exit(90);
            char c = 'R';
            if (write(p[1], &c, 1) != 1)
                _exit(91);
            child_sleep();
            _exit(92);
        }
        close(p[1]);
        char c;
        CHECK(read_full(p[0], &c, 1) == 0, 69);
        close(p[0]);
        CHECK(getsid(h) == h && getpgid(h) == h, 70);
        CHECK(setpgid(h, h) == -1 && errno == EPERM, 71);
        CHECK(kill(h, SIGKILL) == 0, 72);
        CHECK(waitpid(h, &status, 0) == h, 73);
    }

    /* waitid P_PGID with CLD_STOPPED/CONTINUED/KILLED. */
    {
        pid_t i = fork_own_group(NULL);
        CHECK(i > 0, 74);
        siginfo_t info;
        CHECK(kill(i, SIGSTOP) == 0, 75);
        memset(&info, 0, sizeof(info));
        CHECK(waitid(P_PGID, i, &info, WSTOPPED) == 0 &&
              info.si_pid == i && info.si_code == CLD_STOPPED &&
              info.si_status == SIGSTOP, 76);
        CHECK(kill(i, SIGCONT) == 0, 77);
        memset(&info, 0, sizeof(info));
        CHECK(waitid(P_PGID, i, &info, WCONTINUED) == 0 &&
              info.si_pid == i && info.si_code == CLD_CONTINUED,
              78);
        CHECK(kill(i, SIGKILL) == 0, 79);
        memset(&info, 0, sizeof(info));
        CHECK(waitid(P_PID, i, &info, WEXITED) == 0 &&
              info.si_pid == i && info.si_code == CLD_KILLED &&
              info.si_status == SIGKILL, 80);
        CHECK(waitid(P_PGID, 99999, &info, WEXITED | WNOHANG) ==
                  -1 &&
              errno == ECHILD, 81);
    }

    /* Tty foreground group, SIGTTIN, SIGTTOU. */
    {
        CHECK(tcgetpgrp(0) == getpgrp(), 82); /* unclaimed */
        pid_t fg = fork_own_group(NULL);
        CHECK(fg > 0, 83);
        CHECK(tcsetpgrp(0, fg) == 0, 84);
        CHECK(tcgetpgrp(0) == fg, 85);
        /* Background child reading /dev/tty: SIGTTIN stop. */
        int p[2];
        CHECK(pipe(p) == 0, 86);
        pid_t bg = fork();
        CHECK(bg >= 0, 87);
        if (bg == 0) {
            close(p[0]);
            if (setpgid(0, 0) != 0)
                _exit(90);
            int tty = open("/dev/tty", O_RDONLY | O_NONBLOCK);
            if (tty < 0)
                _exit(91);
            char c = 'R';
            if (write(p[1], &c, 1) != 1)
                _exit(92);
            for (;;) {
                char buf[8];
                ssize_t n = read(tty, buf, sizeof(buf));
                if (n < 0 && errno == EINTR)
                    continue; /* resumed, now foreground */
                if (n < 0 && errno == EAGAIN)
                    _exit(24);
                _exit(93);
            }
        }
        close(p[1]);
        char c;
        CHECK(read_full(p[0], &c, 1) == 0, 88);
        close(p[0]);
        CHECK(waitpid(bg, &status, WUNTRACED) == bg &&
              WIFSTOPPED(status) && WSTOPSIG(status) == SIGTTIN,
              89);
        /* Background tcsetpgrp with SIGTTOU blocked proceeds. */
        sigset_t set, old;
        sigemptyset(&set);
        sigaddset(&set, SIGTTOU);
        CHECK(sigprocmask(SIG_BLOCK, &set, &old) == 0, 90);
        CHECK(tcsetpgrp(0, bg) == 0, 91);
        CHECK(sigprocmask(SIG_SETMASK, &old, NULL) == 0, 92);
        CHECK(tcgetpgrp(0) == bg, 93);
        CHECK(kill(bg, SIGCONT) == 0, 94);
        CHECK(waitpid(bg, &status, 0) == bg && WIFEXITED(status) &&
              WEXITSTATUS(status) == 24, 95);
        /* SIGTTIN blocked: read fails EIO instead of stopping. */
        CHECK(tcsetpgrp(0, fg) == 0, 96); /* fg dead group of bg
                                              cleared the claim */
        pid_t bg2 = fork();
        CHECK(bg2 >= 0, 97);
        if (bg2 == 0) {
            if (setpgid(0, 0) != 0)
                _exit(90);
            sigset_t s2;
            sigemptyset(&s2);
            sigaddset(&s2, SIGTTIN);
            if (sigprocmask(SIG_BLOCK, &s2, NULL) != 0)
                _exit(91);
            int tty = open("/dev/tty", O_RDONLY | O_NONBLOCK);
            if (tty < 0)
                _exit(92);
            char buf[8];
            ssize_t n = read(tty, buf, sizeof(buf));
            _exit(n < 0 && errno == EIO ? 25 : 93);
        }
        CHECK(waitpid(bg2, &status, WUNTRACED) == bg2 &&
              WIFEXITED(status) && WEXITSTATUS(status) == 25, 98);
        /* Restore foreground to ourselves, kill fg sleeper. */
        CHECK(sigprocmask(SIG_BLOCK, &set, &old) == 0, 99);
        CHECK(tcsetpgrp(0, getpgrp()) == 0, 100);
        CHECK(sigprocmask(SIG_SETMASK, &old, NULL) == 0, 101);
        CHECK(tcgetpgrp(0) == getpgrp(), 102);
        CHECK(kill(fg, SIGKILL) == 0, 103);
        CHECK(waitpid(fg, &status, 0) == fg, 104);
        CHECK(tcsetpgrp(0, 99999) == -1 && errno == ESRCH, 105);
        CHECK(tcgetpgrp(1) == getpgrp(), 106);
    }

    /* POSIX shm + MAP_SHARED + pshared mutex + shared futex. */
    {
        shm_unlink("/m16job"); /* stale from a previous boot */
        int fd = shm_open("/m16job", O_CREAT | O_EXCL | O_RDWR,
                          0600);
        CHECK(fd >= 0, 107);
        CHECK(ftruncate(fd, 8192) == 0, 108);
        struct shm_layout *sh = mmap(NULL, 8192,
                                     PROT_READ | PROT_WRITE,
                                     MAP_SHARED, fd, 0);
        CHECK(sh != MAP_FAILED, 109);
        memset(sh, 0, sizeof(*sh));
        pthread_mutexattr_t attr;
        CHECK(pthread_mutexattr_init(&attr) == 0, 110);
        CHECK(pthread_mutexattr_setpshared(
                  &attr, PTHREAD_PROCESS_SHARED) == 0, 111);
        CHECK(pthread_mutex_init(&sh->mutex, &attr) == 0, 112);
        pid_t k = fork();
        CHECK(k >= 0, 113);
        if (k == 0) {
            int cfd = shm_open("/m16job", O_RDWR, 0600);
            if (cfd < 0)
                _exit(90);
            struct shm_layout *csh =
                mmap(NULL, 8192, PROT_READ | PROT_WRITE,
                     MAP_SHARED, cfd, 0);
            if (csh == MAP_FAILED)
                _exit(91);
            if (pthread_mutex_lock(&csh->mutex) != 0)
                _exit(92);
            csh->counter++;
            memcpy(csh->msg, "shm-shared-ok", 14);
            if (pthread_mutex_unlock(&csh->mutex) != 0)
                _exit(93);
            csh->futex_word = 1;
            /* FUTEX_WAKE without FUTEX_PRIVATE_FLAG. */
            syscall(SYS_futex, &csh->futex_word, 1 /* WAKE */,
                    1, NULL, NULL, 0);
            _exit(26);
        }
        /* FUTEX_WAIT (shared) until the child publishes. */
        struct timespec timeout = {10, 0};
        long frc = syscall(SYS_futex, &sh->futex_word,
                           0 /* WAIT */, 0, &timeout, NULL, 0);
        CHECK(frc == 0 || sh->futex_word == 1, 114);
        CHECK(waitpid(k, &status, 0) == k && WIFEXITED(status) &&
              WEXITSTATUS(status) == 26, 115);
        CHECK(sh->counter == 1 &&
              strcmp(sh->msg, "shm-shared-ok") == 0, 116);
        /* Fork-inherited shared mapping: same frames. */
        pid_t l = fork();
        CHECK(l >= 0, 117);
        if (l == 0) {
            if (pthread_mutex_lock(&sh->mutex) != 0)
                _exit(90);
            sh->counter++;
            if (pthread_mutex_unlock(&sh->mutex) != 0)
                _exit(91);
            _exit(27);
        }
        CHECK(waitpid(l, &status, 0) == l && WIFEXITED(status) &&
              WEXITSTATUS(status) == 27, 118);
        CHECK(sh->counter == 2, 119);
        /* msync writeback visible through pread. */
        CHECK(msync(sh, 8192, MS_SYNC) == 0, 120);
        char buf[64] = {0};
        CHECK(pread(fd, buf, sizeof(buf),
                    (off_t)offsetof(struct shm_layout, msg)) > 0 &&
              strcmp(buf, "shm-shared-ok") == 0, 121);
        CHECK(munmap(sh, 4096) == -1 && errno == EINVAL, 122);
        CHECK(munmap(sh, 8192) == 0, 123);
        CHECK(close(fd) == 0, 124);
        CHECK(shm_unlink("/m16job") == 0, 125);
        CHECK(shm_open("/m16job", O_RDWR, 0600) == -1 &&
              errno == ENOENT, 126);
        CHECK(shm_open("/a/b", O_CREAT | O_RDWR, 0600) == -1 &&
              errno == EINVAL, 127);
    }

    /* MAP_SHARED on a regular file, negatives. */
    {
        unlink("/tmp/m16shared");
        int fd = open("/tmp/m16shared", O_CREAT | O_RDWR, 0600);
        CHECK(fd >= 0, 128);
        CHECK(ftruncate(fd, 4096) == 0, 129);
        char *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                       MAP_SHARED, fd, 0);
        CHECK(m != MAP_FAILED, 130);
        memcpy(m, "file-shared-ok", 15);
        CHECK(msync(m, 4096, MS_SYNC) == 0, 131);
        char buf[32] = {0};
        CHECK(pread(fd, buf, sizeof(buf) - 1, 0) > 0 &&
              strcmp(buf, "file-shared-ok") == 0, 132);
        pid_t n = fork();
        CHECK(n >= 0, 133);
        if (n == 0) {
            memcpy(m, "child-was-here", 15);
            _exit(29);
        }
        CHECK(waitpid(n, &status, 0) == n && WIFEXITED(status) &&
              WEXITSTATUS(status) == 29, 134);
        CHECK(strcmp(m, "child-was-here") == 0, 135);
        CHECK(munmap(m, 4096) == 0, 136);
        /* Exit writeback: child writes, exits without msync. */
        m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED,
                 fd, 0);
        CHECK(m != MAP_FAILED, 137);
        pid_t o = fork();
        CHECK(o >= 0, 138);
        if (o == 0) {
            memcpy(m, "exit-writeback", 15);
            _exit(30);
        }
        CHECK(waitpid(o, &status, 0) == o, 139);
        CHECK(munmap(m, 4096) == 0, 140);
        memset(buf, 0, sizeof(buf));
        CHECK(pread(fd, buf, sizeof(buf) - 1, 0) > 0 &&
              strcmp(buf, "exit-writeback") == 0, 141);
        CHECK(close(fd) == 0, 142);
        int ro = open("/tmp/m16shared", O_RDONLY);
        CHECK(ro >= 0, 143);
        CHECK(mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED,
                   ro, 0) == MAP_FAILED &&
              errno == EACCES, 144);
        close(ro);
        CHECK(mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                   MAP_SHARED | MAP_ANONYMOUS, -1, 0) ==
                  MAP_FAILED &&
              errno == ENOSYS, 145); /* declared limit */
        CHECK(msync((void *)0x1000, 4096, MS_SYNC) == -1 &&
              errno == ENOMEM, 146);
        unlink("/tmp/m16shared");
    }

    printf("MUSL-JOBCTL-OK\n");
    fflush(stdout);
    return 54;
}
