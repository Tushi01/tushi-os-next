/* musl-epoll: epoll/eventfd/timerfd/signalfd/select/pselect/
 * poll/ppoll with real musl wrappers. Exit 48. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/select.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "musl_common.h"

int main(void)
{
    musl_app_name = "musl-epoll";

    /* eventfd: counter, semaphore mode, nonblock EAGAIN, EINVAL */
    int efd = eventfd(5, EFD_NONBLOCK | EFD_CLOEXEC);
    CHECK(efd >= 0, 1);
    uint64_t v = 0;
    CHECK(read(efd, &v, 8) == 8 && v == 5, 2);
    CHECK(read(efd, &v, 8) == -1 && errno == EAGAIN, 3);
    v = 7;
    CHECK(write(efd, &v, 8) == 8, 4);
    v = 3;
    CHECK(write(efd, &v, 8) == 8, 5);
    CHECK(read(efd, &v, 4) == -1 && errno == EINVAL, 6);
    int sfd = eventfd(2, EFD_SEMAPHORE | EFD_NONBLOCK);
    CHECK(sfd >= 0, 7);
    CHECK(read(sfd, &v, 8) == 8 && v == 1, 8);
    CHECK(read(sfd, &v, 8) == 8 && v == 1, 9);
    CHECK(eventfd(0, 0x8000) == -1 && errno == EINVAL, 10);

    /* timerfd monotonic one-shot + interval + gettime */
    int tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK);
    CHECK(tfd >= 0, 11);
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    its.it_value.tv_nsec = 30 * 1000 * 1000;
    CHECK(timerfd_settime(tfd, 0, &its, NULL) == 0, 12);
    CHECK(read(tfd, &v, 8) == -1 && errno == EAGAIN, 13);
    struct pollfd pfd = {tfd, POLLIN, 0};
    CHECK(poll(&pfd, 1, 2000) == 1 && (pfd.revents & POLLIN), 14);
    CHECK(read(tfd, &v, 8) == 8 && v >= 1, 15);
    memset(&its, 0, sizeof(its));
    its.it_value.tv_nsec = 20 * 1000 * 1000;
    its.it_interval.tv_nsec = 20 * 1000 * 1000;
    CHECK(timerfd_settime(tfd, 0, &its, NULL) == 0, 16);
    struct itimerspec cur;
    CHECK(timerfd_gettime(tfd, &cur) == 0 &&
          cur.it_interval.tv_nsec == 20 * 1000 * 1000, 17);
    pfd.revents = 0;
    CHECK(poll(&pfd, 1, 2000) == 1, 18);
    CHECK(read(tfd, &v, 8) == 8 && v >= 1, 19);
    memset(&its, 0, sizeof(its));
    CHECK(timerfd_settime(tfd, 0, &its, NULL) == 0, 20); /* disarm */
    /* realtime abstime in the past fires immediately */
    int rfd = timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK);
    CHECK(rfd >= 0, 21);
    memset(&its, 0, sizeof(its));
    its.it_value.tv_sec = 1; /* 1970: long past */
    CHECK(timerfd_settime(rfd, TFD_TIMER_ABSTIME, &its, NULL) == 0,
          22);
    pfd.fd = rfd;
    pfd.revents = 0;
    CHECK(poll(&pfd, 1, 2000) == 1, 23);
    CHECK(timerfd_create(99, 0) == -1 && errno == EINVAL, 24);

    /* signalfd: blocked SIGUSR1 delivered via fd, not handler */
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGUSR1);
    CHECK(sigprocmask(SIG_BLOCK, &mask, NULL) == 0, 25);
    int sigfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
    CHECK(sigfd >= 0, 26);
    CHECK(raise(SIGUSR1) == 0, 27);
    struct signalfd_siginfo si;
    CHECK(read(sigfd, &si, sizeof(si)) == (ssize_t)sizeof(si) &&
          si.ssi_signo == SIGUSR1, 28);
    CHECK(read(sigfd, &si, sizeof(si)) == -1 && errno == EAGAIN, 29);

    /* pipe + socketpair as epoll targets */
    int pipefd[2];
    CHECK(pipe2(pipefd, O_NONBLOCK) == 0, 30);
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, sv) ==
              0,
          31);

    int ep = epoll_create1(EPOLL_CLOEXEC);
    CHECK(ep >= 0, 32);
    struct epoll_event ev, events[8];
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN;
    ev.data.u64 = 1001;
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, efd, &ev) == 0, 33);
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, efd, &ev) == -1 &&
              errno == EEXIST,
          34);
    ev.data.u64 = 1002;
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, pipefd[0], &ev) == 0, 35);
    ev.data.u64 = 1003;
    ev.events = EPOLLIN | EPOLLET;
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, sv[0], &ev) == 0, 36);
    ev.data.u64 = 1004;
    ev.events = EPOLLIN;
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, sigfd, &ev) == 0, 37);
    ev.data.u64 = 1005;
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, tfd, &ev) == 0, 38);
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, ep, &ev) == -1 &&
              errno == EINVAL,
          39);
    CHECK(epoll_ctl(ep, EPOLL_CTL_DEL, 31, NULL) == -1 &&
              errno == EBADF,
          40);

    /* efd has counter 10 pending: level-triggered report */
    int n = epoll_wait(ep, events, 8, 1000);
    CHECK(n >= 1, 41);
    int saw_efd = 0;
    for (int i = 0; i < n; i++)
        if (events[i].data.u64 == 1001 &&
            (events[i].events & EPOLLIN))
            saw_efd = 1;
    CHECK(saw_efd, 42);
    CHECK(read(efd, &v, 8) == 8 && v == 10, 43);
    CHECK(epoll_wait(ep, events, 8, 0) == 0, 44);

    /* pipe data wakes epoll; MOD to ONESHOT; DEL */
    CHECK(write(pipefd[1], "x", 1) == 1, 45);
    n = epoll_wait(ep, events, 8, 1000);
    CHECK(n == 1 && events[0].data.u64 == 1002, 46);
    ev.events = EPOLLIN | EPOLLONESHOT;
    ev.data.u64 = 2002;
    CHECK(epoll_ctl(ep, EPOLL_CTL_MOD, pipefd[0], &ev) == 0, 47);
    n = epoll_wait(ep, events, 8, 1000);
    CHECK(n == 1 && events[0].data.u64 == 2002, 48);
    CHECK(epoll_wait(ep, events, 8, 0) == 0, 49); /* oneshot spent */
    CHECK(epoll_ctl(ep, EPOLL_CTL_DEL, pipefd[0], NULL) == 0, 50);
    CHECK(epoll_ctl(ep, EPOLL_CTL_DEL, pipefd[0], NULL) == -1 &&
              errno == ENOENT,
          51);
    char ch;
    CHECK(read(pipefd[0], &ch, 1) == 1, 52);

    /* edge-triggered socket: one report until drained+new data */
    CHECK(write(sv[1], "ab", 2) == 2, 53);
    n = epoll_wait(ep, events, 8, 1000);
    CHECK(n == 1 && events[0].data.u64 == 1003, 54);
    CHECK(epoll_wait(ep, events, 8, 0) == 0, 55); /* no re-report */
    char buf[8];
    CHECK(read(sv[0], buf, 2) == 2, 56);
    CHECK(write(sv[1], "c", 1) == 1, 57);
    n = epoll_wait(ep, events, 8, 1000);
    CHECK(n == 1 && events[0].data.u64 == 1003, 58);
    CHECK(read(sv[0], buf, 1) == 1, 59);

    /* signalfd through epoll */
    CHECK(raise(SIGUSR1) == 0, 60);
    n = epoll_wait(ep, events, 8, 1000);
    CHECK(n == 1 && events[0].data.u64 == 1004, 61);
    CHECK(read(sigfd, &si, sizeof(si)) == (ssize_t)sizeof(si), 62);

    /* closed target leaves the set silently */
    ev.events = EPOLLIN;
    ev.data.u64 = 1006;
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, sfd, &ev) == 0, 63);
    close(sfd);
    CHECK(epoll_wait(ep, events, 8, 0) == 0, 64);
    CHECK(epoll_wait(ep, events, 0, 0) == -1 && errno == EINVAL,
          65);

    /* select / pselect / poll / ppoll on pipe+eventfd */
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(pipefd[0], &rfds);
    FD_SET(efd, &rfds);
    struct timeval tv = {0, 0};
    CHECK(select(32, &rfds, NULL, NULL, &tv) == 0, 66);
    CHECK(write(pipefd[1], "y", 1) == 1, 67);
    v = 1;
    CHECK(write(efd, &v, 8) == 8, 68);
    FD_ZERO(&rfds);
    FD_SET(pipefd[0], &rfds);
    FD_SET(efd, &rfds);
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    CHECK(select(32, &rfds, NULL, NULL, &tv) == 2 &&
              FD_ISSET(pipefd[0], &rfds) && FD_ISSET(efd, &rfds),
          69);
    FD_ZERO(&rfds);
    FD_SET(31, &rfds); /* closed fd */
    tv.tv_sec = 0;
    CHECK(select(32, &rfds, NULL, NULL, &tv) == -1 &&
              errno == EBADF,
          70);
    CHECK(select(-1, NULL, NULL, NULL, &tv) == -1 &&
              errno == EINVAL,
          71);
    struct timespec ts = {0, 0};
    FD_ZERO(&rfds);
    FD_SET(pipefd[0], &rfds);
    CHECK(pselect(32, &rfds, NULL, NULL, &ts, NULL) == 1, 72);
    struct pollfd pfds[2] = {{pipefd[0], POLLIN, 0},
                             {efd, POLLIN, 0}};
    CHECK(poll(pfds, 2, 0) == 2, 73);
    struct timespec pts = {0, 0};
    pfds[0].revents = pfds[1].revents = 0;
    CHECK(ppoll(pfds, 2, &pts, NULL) == 2, 74);
    struct pollfd bad = {31, POLLIN, 0};
    CHECK(poll(&bad, 1, 0) == 1 && (bad.revents & POLLNVAL), 75);

    printf("MUSL-EPOLL-OK\n");
    fflush(stdout);
    return 48;
}
