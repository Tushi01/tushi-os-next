/* musl-net (M17): external AF_INET against the harness peer
 * (gateway 10.0.2.2, DNS 10.0.2.3 on the socket netdev; the same
 * addresses slirp would hand out). Real wire traffic: musl
 * getaddrinfo over UDP DNS, persistent TCP echo/source/RST,
 * nonblocking connect, UDP echo + ICMP refused, socket options
 * and timeouts. Exit 53. Internet egress is NOT TESTED here. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include "musl_common.h"

#define GW_IP 0x0a000202u /* 10.0.2.2 */

static void gw_addr(struct sockaddr_in *a, int port)
{
    memset(a, 0, sizeof(*a));
    a->sin_family = AF_INET;
    a->sin_port = htons((uint16_t)port);
    a->sin_addr.s_addr = htonl(GW_IP);
}

static int recv_exact(int fd, unsigned char *buf, int len)
{
    int done = 0;
    while (done < len) {
        int n = recv(fd, buf + done, (size_t)(len - done), 0);
        if (n <= 0)
            return -1;
        done += n;
    }
    return 0;
}

int main(void)
{
    musl_app_name = "musl-net";
    struct sockaddr_in a;
    char buf[2048];

    /* DNS: musl resolver over real UDP to 10.0.2.3
     * (/etc/resolv.conf rewritten from the DHCP lease). */
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    CHECK(getaddrinfo("peer.test", "18081", &hints, &res) == 0 &&
              res != NULL,
          1);
    struct sockaddr_in *sin = (struct sockaddr_in *)res->ai_addr;
    CHECK(ntohl(sin->sin_addr.s_addr) == GW_IP &&
              ntohs(sin->sin_port) == 18081,
          2);
    int cs = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(cs >= 0, 3);
    CHECK(connect(cs, res->ai_addr, res->ai_addrlen) == 0, 4);
    freeaddrinfo(res);
    CHECK(send(cs, "dns-tcp-hello", 13, 0) == 13, 5);
    CHECK(recv_exact(cs, (unsigned char *)buf, 13) == 0 &&
              memcmp(buf, "dns-tcp-hello", 13) == 0,
          6);
    printf("MUSL-NET-DNS-OK\n");
    fflush(stdout);

    /* NXDOMAIN is a resolver failure, not a fake address. */
    res = NULL;
    CHECK(getaddrinfo("nx.test", "80", &hints, &res) != 0, 7);
    if (res)
        freeaddrinfo(res);

    /* Options on the live connection. */
    int one = 1, val = 0;
    socklen_t vlen = sizeof(val);
    CHECK(setsockopt(cs, IPPROTO_TCP, TCP_NODELAY, &one,
                     sizeof(one)) == 0,
          8);
    CHECK(getsockopt(cs, IPPROTO_TCP, TCP_MAXSEG, &val, &vlen) ==
                  0 &&
              val >= 536 && val <= 1460,
          9);
    val = 99;
    CHECK(setsockopt(cs, IPPROTO_IP, IP_TTL, &val, sizeof(val)) ==
              0,
          10);
    val = 0;
    vlen = sizeof(val);
    CHECK(getsockopt(cs, IPPROTO_IP, IP_TTL, &val, &vlen) == 0 &&
              val == 99,
          11);
    val = 7200;
    CHECK(setsockopt(cs, IPPROTO_TCP, TCP_KEEPIDLE, &val,
                     sizeof(val)) == 0,
          12);
    struct linger ling = {1, 5};
    CHECK(setsockopt(cs, SOL_SOCKET, SO_LINGER, &ling,
                     sizeof(ling)) == 0,
          13);
    struct linger ling2 = {0, 0};
    vlen = sizeof(ling2);
    CHECK(getsockopt(cs, SOL_SOCKET, SO_LINGER, &ling2, &vlen) ==
                  0 &&
              ling2.l_onoff == 1 && ling2.l_linger == 5,
          14);
    val = 3;
    CHECK(setsockopt(cs, SOL_SOCKET, SO_PRIORITY, &val,
                     sizeof(val)) == 0,
          15);
    /* peer/local names on the external connection */
    struct sockaddr_in peer, local;
    socklen_t plen = sizeof(peer);
    CHECK(getpeername(cs, (struct sockaddr *)&peer, &plen) == 0 &&
              ntohl(peer.sin_addr.s_addr) == GW_IP &&
              ntohs(peer.sin_port) == 18081,
          16);
    plen = sizeof(local);
    CHECK(getsockname(cs, (struct sockaddr *)&local, &plen) == 0 &&
              ntohs(local.sin_port) >= 49152,
          17);

    /* Large echo: 30000 bytes in chunks, interleaved recv. */
    static unsigned char pat[30000], got[30000];
    for (int i = 0; i < 30000; i++)
        pat[i] = (unsigned char)(i * 31 + 7);
    int sent = 0, recvd = 0;
    while (recvd < 30000) {
        if (sent < 30000) {
            int chunk = 30000 - sent > 4096 ? 4096 : 30000 - sent;
            int n = send(cs, pat + sent, (size_t)chunk, 0);
            CHECK(n > 0, 18);
            sent += n;
        }
        int n = recv(cs, got + recvd, (size_t)(30000 - recvd), 0);
        CHECK(n > 0, 19);
        recvd += n;
    }
    CHECK(memcmp(pat, got, 30000) == 0, 20);
    /* MSG_PEEK + WAITALL, then shutdown WR -> peer FIN -> EOF. */
    CHECK(send(cs, "peekme!!", 8, 0) == 8, 21);
    CHECK(recv(cs, buf, 4, MSG_PEEK) == 4 &&
              memcmp(buf, "peek", 4) == 0,
          22);
    CHECK(recv(cs, buf, 8, MSG_WAITALL) == 8 &&
              memcmp(buf, "peekme!!", 8) == 0,
          23);
    CHECK(shutdown(cs, SHUT_WR) == 0, 24);
    CHECK(recv(cs, buf, sizeof(buf), 0) == 0, 25);
    close(cs);
    printf("MUSL-NET-TCP-OK\n");
    fflush(stdout);

    /* Source server: 65536 pattern bytes then FIN. */
    int ss = socket(AF_INET, SOCK_STREAM, 0);
    gw_addr(&a, 18082);
    CHECK(connect(ss, (struct sockaddr *)&a, sizeof(a)) == 0, 26);
    long total = 0;
    int bad = 0;
    for (;;) {
        int n = recv(ss, buf, sizeof(buf), 0);
        if (n == 0)
            break;
        CHECK(n > 0, 27);
        for (int i = 0; i < n; i++)
            if ((unsigned char)buf[i] !=
                (unsigned char)((total + i) * 17 + 3))
                bad = 1;
        total += n;
    }
    CHECK(total == 65536 && !bad, 28);
    close(ss);
    printf("MUSL-NET-TCP-SOURCE-OK\n");
    fflush(stdout);

    /* Nonblocking connect success via poll + SO_ERROR. */
    int nb = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    CHECK(nb >= 0, 29);
    gw_addr(&a, 18081);
    int rc = connect(nb, (struct sockaddr *)&a, sizeof(a));
    CHECK(rc == 0 || errno == EINPROGRESS, 30);
    if (rc != 0) {
        struct pollfd pfd = {nb, POLLOUT, 0};
        CHECK(poll(&pfd, 1, 5000) == 1 && (pfd.revents & POLLOUT),
              31);
        val = -1;
        vlen = sizeof(val);
        CHECK(getsockopt(nb, SOL_SOCKET, SO_ERROR, &val, &vlen) ==
                      0 &&
                  val == 0,
              32);
    }
    /* nonblock recv empty: EAGAIN; poll readable after echo */
    CHECK(recv(nb, buf, sizeof(buf), 0) == -1 && errno == EAGAIN,
          33);
    CHECK(send(nb, "nb-echo", 7, 0) == 7, 34);
    struct pollfd pfd = {nb, POLLIN, 0};
    CHECK(poll(&pfd, 1, 5000) == 1 && (pfd.revents & POLLIN), 35);
    CHECK(recv(nb, buf, 7, 0) == 7 && memcmp(buf, "nb-echo", 7) == 0,
          36);
    close(nb);

    /* Nonblocking connect refused: POLLERR + SO_ERROR. */
    int nr = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    gw_addr(&a, 59997);
    rc = connect(nr, (struct sockaddr *)&a, sizeof(a));
    CHECK(rc == -1 && errno == EINPROGRESS, 37);
    pfd.fd = nr;
    pfd.events = POLLOUT;
    pfd.revents = 0;
    CHECK(poll(&pfd, 1, 5000) == 1 &&
              (pfd.revents & (POLLERR | POLLHUP | POLLOUT)),
          38);
    val = 0;
    vlen = sizeof(val);
    CHECK(getsockopt(nr, SOL_SOCKET, SO_ERROR, &val, &vlen) == 0 &&
              val == ECONNREFUSED,
          39);
    close(nr);

    /* Blocking connect refused. */
    int br = socket(AF_INET, SOCK_STREAM, 0);
    gw_addr(&a, 59997);
    CHECK(connect(br, (struct sockaddr *)&a, sizeof(a)) == -1 &&
              errno == ECONNREFUSED,
          40);
    close(br);
    printf("MUSL-NET-CONNECT-OK\n");
    fflush(stdout);

    /* RST mid-connection: error, never fake data/EOF success. */
    int rs = socket(AF_INET, SOCK_STREAM, 0);
    gw_addr(&a, 18085);
    CHECK(connect(rs, (struct sockaddr *)&a, sizeof(a)) == 0, 41);
    CHECK(send(rs, "rst-please", 10, MSG_NOSIGNAL) == 10, 42);
    struct timeval tv = {3, 0};
    setsockopt(rs, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    rc = recv(rs, buf, sizeof(buf), 0);
    CHECK(rc == -1 && errno == ECONNRESET, 43);
    close(rs);

    /* RCVTIMEO on a silent established connection. */
    int ts = socket(AF_INET, SOCK_STREAM, 0);
    gw_addr(&a, 18081);
    CHECK(connect(ts, (struct sockaddr *)&a, sizeof(a)) == 0, 44);
    tv.tv_sec = 0;
    tv.tv_usec = 200000;
    CHECK(setsockopt(ts, SOL_SOCKET, SO_RCVTIMEO, &tv,
                     sizeof(tv)) == 0,
          45);
    CHECK(recv(ts, buf, sizeof(buf), 0) == -1 && errno == EAGAIN,
          46);
    close(ts);

    /* UDP external echo: unconnected + connected. */
    int us = socket(AF_INET, SOCK_DGRAM, 0);
    gw_addr(&a, 18053);
    CHECK(sendto(us, "udp-ext", 7, 0, (struct sockaddr *)&a,
                 sizeof(a)) == 7,
          47);
    struct sockaddr_in from;
    socklen_t flen = sizeof(from);
    tv.tv_sec = 3;
    tv.tv_usec = 0;
    setsockopt(us, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    CHECK(recvfrom(us, buf, sizeof(buf), 0,
                   (struct sockaddr *)&from, &flen) == 7 &&
              memcmp(buf, "udp-ext", 7) == 0 &&
              ntohl(from.sin_addr.s_addr) == GW_IP &&
              ntohs(from.sin_port) == 18053,
          48);
    CHECK(connect(us, (struct sockaddr *)&a, sizeof(a)) == 0, 49);
    CHECK(send(us, "udp-conn", 8, 0) == 8, 50);
    CHECK(recv(us, buf, sizeof(buf), 0) == 8 &&
              memcmp(buf, "udp-conn", 8) == 0,
          51);
    /* big datagram near MTU */
    static unsigned char big[1400];
    memset(big, 0x5a, sizeof(big));
    CHECK(send(us, big, sizeof(big), 0) == (int)sizeof(big), 52);
    CHECK(recv(us, buf, sizeof(buf), 0) == (int)sizeof(big) &&
              buf[0] == 0x5a && buf[1399] == 0x5a,
          53);
    close(us);

    /* Connected UDP to closed port: ICMP -> ECONNREFUSED. */
    int uc = socket(AF_INET, SOCK_DGRAM, 0);
    gw_addr(&a, 59996);
    CHECK(connect(uc, (struct sockaddr *)&a, sizeof(a)) == 0, 54);
    CHECK(send(uc, "x", 1, 0) == 1, 55);
    tv.tv_sec = 3;
    tv.tv_usec = 0;
    setsockopt(uc, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    CHECK(recv(uc, buf, sizeof(buf), 0) == -1 &&
              errno == ECONNREFUSED,
          56);
    close(uc);

    /* Broadcast gate. */
    int bs = socket(AF_INET, SOCK_DGRAM, 0);
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(18053);
    a.sin_addr.s_addr = htonl(0xffffffffu);
    CHECK(sendto(bs, "b", 1, 0, (struct sockaddr *)&a,
                 sizeof(a)) == -1 &&
              errno == EACCES,
          57);
    CHECK(setsockopt(bs, SOL_SOCKET, SO_BROADCAST, &one,
                     sizeof(one)) == 0,
          58);
    CHECK(sendto(bs, "b", 1, 0, (struct sockaddr *)&a,
                 sizeof(a)) == 1,
          59);
    close(bs);
    printf("MUSL-NET-UDP-OK\n");
    fflush(stdout);

    /* Fork child does its own external TCP echo. */
    pid_t pid = fork();
    CHECK(pid >= 0, 60);
    if (pid == 0) {
        int c = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in ca;
        gw_addr(&ca, 18081);
        if (c < 0 || connect(c, (struct sockaddr *)&ca,
                             sizeof(ca)) != 0)
            _exit(90);
        if (send(c, "fork-ext", 8, 0) != 8)
            _exit(91);
        char b[8];
        if (recv_exact(c, (unsigned char *)b, 8) != 0 ||
            memcmp(b, "fork-ext", 8) != 0)
            _exit(92);
        _exit(0);
    }
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
              WEXITSTATUS(status) == 0,
          61);

    printf("MUSL-NET-OK\n");
    fflush(stdout);
    return 53;
}
