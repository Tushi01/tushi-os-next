/* musl-time-signal: static musl time + signals. Exit 34. */
#include "musl_common.h"
#include <string.h>
#include <time.h>
#include <signal.h>
#include <unistd.h>
#include <sys/time.h>
#include <errno.h>

static volatile sig_atomic_t got_usr1;
static volatile sig_atomic_t got_alrm;
static void on_usr1(int sig) { (void)sig; got_usr1++; }
static void on_alrm(int sig) { (void)sig; got_alrm++; }

int main(void)
{
    musl_app_name = "musl-time-signal";
    struct timespec mono, real;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &mono) == 0, 1);
    CHECK(clock_gettime(CLOCK_REALTIME, &real) == 0, 2);
    CHECK(real.tv_sec > 1700000000, 3); /* RTC sane (2023+) */
    struct timeval tv;
    CHECK(gettimeofday(&tv, NULL) == 0 && tv.tv_sec >= real.tv_sec,
          4);
    struct timespec res;
    CHECK(clock_getres(CLOCK_MONOTONIC, &res) == 0 &&
          res.tv_sec == 0 && res.tv_nsec == 10000000, 5);
    struct timespec slp = {0, 30 * 1000 * 1000};
    CHECK(nanosleep(&slp, NULL) == 0, 6);
    struct timespec mono2;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &mono2) == 0, 7);
    CHECK(mono2.tv_sec > mono.tv_sec ||
          mono2.tv_nsec >= mono.tv_nsec, 8);
    /* clock_nanosleep absolute deadline in the near future */
    struct timespec deadline = mono2;
    deadline.tv_nsec += 40 * 1000 * 1000;
    if (deadline.tv_nsec >= 1000000000) {
        deadline.tv_nsec -= 1000000000;
        deadline.tv_sec++;
    }
    CHECK(clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME,
                          &deadline, NULL) == 0, 9);
    /* sigaction + raise */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_usr1;
    CHECK(sigaction(SIGUSR1, &sa, NULL) == 0, 10);
    CHECK(raise(SIGUSR1) == 0 && got_usr1 == 1, 11);
    /* blocked signal stays pending, delivered on unblock */
    sigset_t set, old;
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    CHECK(sigprocmask(SIG_BLOCK, &set, &old) == 0, 12);
    CHECK(raise(SIGUSR1) == 0 && got_usr1 == 1, 13);
    sigset_t pending;
    CHECK(sigpending(&pending) == 0 &&
          sigismember(&pending, SIGUSR1) == 1, 14);
    CHECK(sigprocmask(SIG_SETMASK, &old, NULL) == 0, 15);
    CHECK(got_usr1 == 2, 16);
    /* setitimer ITIMER_REAL delivers SIGALRM */
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_alrm;
    CHECK(sigaction(SIGALRM, &sa, NULL) == 0, 17);
    struct itimerval it = {{0, 0}, {0, 50000}};
    CHECK(setitimer(ITIMER_REAL, &it, NULL) == 0, 18);
    for (int i = 0; i < 200 && !got_alrm; i++) {
        struct timespec w = {0, 10 * 1000 * 1000};
        nanosleep(&w, NULL);
    }
    CHECK(got_alrm == 1, 19);
    printf("MUSL-TIME-SIGNAL-OK\n");
    return 34;
}
