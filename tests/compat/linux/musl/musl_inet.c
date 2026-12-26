/* musl-inet: AF_INET TCP/UDP loopback (127.0.0.1), options,
 * nonblocking, shutdown, negatives. External TCP/UDP/DNS/TLS
 * are proven by musl-net/musl-tls against the harness peer
 * (M17); here a closed external port must refuse honestly
 * (ECONNREFUSED with a NIC, ENETUNREACH without). Exit 50. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include "musl_common.h"

static void loop_addr(struct sockaddr_in *a, int port)
{
    memset(a, 0, sizeof(*a));
    a->sin_family = AF_INET;
    a->sin_port = htons((uint16_t)port);
    a->sin_addr.s_addr = htonl(0x7f000001u);
}

int main(void)
{
    musl_app_name = "musl-inet";
    char buf[128];

    /* TCP listener on loopback, ephemeral port discovery */
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(ls >= 0, 1);
    int one = 1;
    CHECK(setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one,
                     sizeof(one)) == 0,
          2);
    struct sockaddr_in a;
    loop_addr(&a, 0);
    CHECK(bind(ls, (struct sockaddr *)&a, sizeof(a)) == 0, 3);
    struct sockaddr_in bound;
    socklen_t blen = sizeof(bound);
    CHECK(getsockname(ls, (struct sockaddr *)&bound, &blen) == 0 &&
              ntohs(bound.sin_port) >= 49152,
          4);
    int port = ntohs(bound.sin_port);
    CHECK(listen(ls, 4) == 0, 5);
    /* duplicate bind: EADDRINUSE */
    int dup_ls = socket(AF_INET, SOCK_STREAM, 0);
    loop_addr(&a, port);
    CHECK(bind(dup_ls, (struct sockaddr *)&a, sizeof(a)) == -1 &&
              errno == EADDRINUSE,
          6);
    close(dup_ls);
    /* privileged port as uid 1000: EACCES */
    int priv = socket(AF_INET, SOCK_STREAM, 0);
    loop_addr(&a, 80);
    CHECK(bind(priv, (struct sockaddr *)&a, sizeof(a)) == -1 &&
              errno == EACCES,
          7);
    close(priv);
    /* non-local bind: EADDRNOTAVAIL */
    int nl = socket(AF_INET, SOCK_STREAM, 0);
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(18081);
    a.sin_addr.s_addr = htonl(0x0a000263u); /* 10.0.2.99 */
    CHECK(bind(nl, (struct sockaddr *)&a, sizeof(a)) == -1 &&
              errno == EADDRNOTAVAIL,
          8);
    close(nl);
    /* connect to closed loopback port: ECONNREFUSED */
    int refused = socket(AF_INET, SOCK_STREAM, 0);
    loop_addr(&a, 59999);
    CHECK(connect(refused, (struct sockaddr *)&a, sizeof(a)) == -1 &&
              errno == ECONNREFUSED,
          9);
    close(refused);
    /* external TCP to a closed gateway port: real refusal
     * (ECONNREFUSED with NIC+peer, ENETUNREACH/ETIMEDOUT with
     * no NIC/egress), never fake success. Bounded by SNDTIMEO. */
    int ext = socket(AF_INET, SOCK_STREAM, 0);
    struct timeval ctv = {2, 0};
    setsockopt(ext, SOL_SOCKET, SO_SNDTIMEO, &ctv, sizeof(ctv));
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(59997);
    a.sin_addr.s_addr = htonl(0x0a000202u); /* slirp gateway */
    CHECK(connect(ext, (struct sockaddr *)&a, sizeof(a)) == -1 &&
              (errno == ECONNREFUSED || errno == ENETUNREACH ||
               errno == ETIMEDOUT || errno == EHOSTUNREACH),
          10);
    close(ext);

    /* connect/accept/data both ways, names, options */
    int cs = socket(AF_INET, SOCK_STREAM, 0);
    loop_addr(&a, port);
    CHECK(connect(cs, (struct sockaddr *)&a, sizeof(a)) == 0, 11);
    struct sockaddr_in peer;
    socklen_t plen = sizeof(peer);
    int as = accept4(ls, (struct sockaddr *)&peer, &plen,
                     SOCK_NONBLOCK);
    CHECK(as >= 0 && ntohl(peer.sin_addr.s_addr) == 0x7f000001u &&
              ntohs(peer.sin_port) >= 49152,
          12);
    plen = sizeof(peer);
    CHECK(getpeername(cs, (struct sockaddr *)&peer, &plen) == 0 &&
              ntohs(peer.sin_port) == port,
          13);
    CHECK(setsockopt(cs, IPPROTO_TCP, TCP_NODELAY, &one,
                     sizeof(one)) == 0,
          14);
    int val = 0;
    socklen_t vlen = sizeof(val);
    CHECK(getsockopt(cs, IPPROTO_TCP, TCP_NODELAY, &val, &vlen) ==
                  0 &&
              val == 1,
          15);
    vlen = sizeof(val);
    CHECK(getsockopt(cs, SOL_SOCKET, SO_TYPE, &val, &vlen) == 0 &&
              val == SOCK_STREAM,
          16);
    vlen = sizeof(val);
    CHECK(getsockopt(cs, SOL_SOCKET, SO_ERROR, &val, &vlen) == 0 &&
              val == 0,
          17);
    CHECK(getsockopt(cs, SOL_SOCKET, 9999, &val, &vlen) == -1 &&
              errno == ENOPROTOOPT,
          18);
    CHECK(send(cs, "tcp-hello", 9, 0) == 9, 19);
    struct pollfd pfd = {as, POLLIN, 0};
    CHECK(poll(&pfd, 1, 1000) == 1 && (pfd.revents & POLLIN), 20);
    CHECK(recv(as, buf, sizeof(buf), 0) == 9 &&
              memcmp(buf, "tcp-hello", 9) == 0,
          21);
    /* nonblocking empty recv: EAGAIN */
    CHECK(recv(as, buf, sizeof(buf), 0) == -1 && errno == EAGAIN,
          22);
    CHECK(send(as, "tcp-reply", 9, MSG_NOSIGNAL) == 9, 23);
    CHECK(recv(cs, buf, 9, MSG_WAITALL) == 9 &&
              memcmp(buf, "tcp-reply", 9) == 0,
          24);
    /* double connect: EISCONN; listen on connected: EINVAL-ish */
    loop_addr(&a, port);
    CHECK(connect(cs, (struct sockaddr *)&a, sizeof(a)) == -1 &&
              errno == EISCONN,
          25);
    /* shutdown WR -> peer EOF; close -> POLLHUP on peer */
    CHECK(shutdown(cs, SHUT_WR) == 0, 26);
    CHECK(recv(as, buf, sizeof(buf), 0) == 0, 27);
    close(cs);
    close(as);

    /* fork peer over TCP loopback */
    pid_t pid = fork();
    CHECK(pid >= 0, 28);
    if (pid == 0) {
        int c = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in ca;
        loop_addr(&ca, port);
        if (c < 0 || connect(c, (struct sockaddr *)&ca,
                             sizeof(ca)) != 0)
            _exit(90);
        if (send(c, "fork-tcp", 8, 0) != 8)
            _exit(91);
        char b[8];
        if (recv(c, b, 8, MSG_WAITALL) != 8 ||
            memcmp(b, "fork-ack", 8) != 0)
            _exit(92);
        _exit(0);
    }
    int as2 = accept(ls, NULL, NULL);
    CHECK(as2 >= 0, 29);
    CHECK(recv(as2, buf, 8, MSG_WAITALL) == 8 &&
              memcmp(buf, "fork-tcp", 8) == 0,
          30);
    CHECK(send(as2, "fork-ack", 8, 0) == 8, 31);
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
              WEXITSTATUS(status) == 0,
          32);
    close(as2);
    close(ls);

    /* UDP loopback: bind, sendto/recvfrom, connected, refused */
    int us = socket(AF_INET, SOCK_DGRAM, 0);
    loop_addr(&a, 0);
    CHECK(bind(us, (struct sockaddr *)&a, sizeof(a)) == 0, 33);
    blen = sizeof(bound);
    CHECK(getsockname(us, (struct sockaddr *)&bound, &blen) == 0,
          34);
    int uport = ntohs(bound.sin_port);
    int uc = socket(AF_INET, SOCK_DGRAM, 0);
    loop_addr(&a, uport);
    CHECK(sendto(uc, "udp1", 4, 0, (struct sockaddr *)&a,
                 sizeof(a)) == 4,
          35);
    struct sockaddr_in from;
    socklen_t flen = sizeof(from);
    CHECK(recvfrom(us, buf, sizeof(buf), 0,
                   (struct sockaddr *)&from, &flen) == 4 &&
              memcmp(buf, "udp1", 4) == 0 &&
              ntohl(from.sin_addr.s_addr) == 0x7f000001u,
          36);
    CHECK(sendto(us, "udp2", 4, 0, (struct sockaddr *)&from,
                 flen) == 4,
          37);
    CHECK(recv(uc, buf, sizeof(buf), 0) == 4 &&
              memcmp(buf, "udp2", 4) == 0,
          38);
    loop_addr(&a, uport);
    CHECK(connect(uc, (struct sockaddr *)&a, sizeof(a)) == 0, 39);
    CHECK(send(uc, "udp3", 4, 0) == 4, 40);
    CHECK(recv(us, buf, sizeof(buf), 0) == 4 &&
              memcmp(buf, "udp3", 4) == 0,
          41);
    /* SO_RCVTIMEO: recv times out with EAGAIN */
    struct timeval tv = {0, 50000};
    CHECK(setsockopt(uc, SOL_SOCKET, SO_RCVTIMEO, &tv,
                     sizeof(tv)) == 0,
          42);
    CHECK(recv(uc, buf, sizeof(buf), 0) == -1 && errno == EAGAIN,
          43);
    tv.tv_sec = 0;
    tv.tv_usec = 0;
    CHECK(setsockopt(uc, SOL_SOCKET, SO_RCVTIMEO, &tv,
                     sizeof(tv)) == 0,
          44);
    /* connected UDP to closed port: ECONNREFUSED on recv */
    int uc2 = socket(AF_INET, SOCK_DGRAM, 0);
    loop_addr(&a, 59998);
    CHECK(connect(uc2, (struct sockaddr *)&a, sizeof(a)) == 0, 45);
    CHECK(send(uc2, "x", 1, 0) == 1, 46);
    struct timeval tv2 = {2, 0};
    setsockopt(uc2, SOL_SOCKET, SO_RCVTIMEO, &tv2, sizeof(tv2));
    CHECK(recv(uc2, buf, sizeof(buf), 0) == -1 &&
              errno == ECONNREFUSED,
          47);
    close(uc2);
    /* sendmsg/recvmsg with iov */
    struct iovec iov[2] = {{(void *)"msg-", 4}, {(void *)"iov", 3}};
    struct msghdr mh;
    memset(&mh, 0, sizeof(mh));
    mh.msg_iov = iov;
    mh.msg_iovlen = 2;
    /* one datagram gathered from both iovecs */
    CHECK(sendmsg(uc, &mh, 0) == 7, 48);
    struct iovec riov[2] = {{buf, 4}, {buf + 4, 3}};
    struct msghdr rmh;
    memset(&rmh, 0, sizeof(rmh));
    rmh.msg_iov = riov;
    rmh.msg_iovlen = 2;
    CHECK(recvmsg(us, &rmh, 0) == 7 &&
              memcmp(buf, "msg-iov", 7) == 0,
          49);
    /* ancillary data is honestly refused */
    char cbuf[64];
    mh.msg_control = cbuf;
    mh.msg_controllen = sizeof(cbuf);
    CHECK(sendmsg(uc, &mh, 0) == -1 && errno == EINVAL, 50);
    close(uc);
    close(us);

    printf("MUSL-INET-OK\n");
    fflush(stdout);
    return 50;
}
