/* musl-unix: AF_UNIX stream+dgram, bind path in VFS, permissions,
 * unlink, abstract names, fork peer, negatives. Exit 49. */
#define _GNU_SOURCE
#include <errno.h>
#include <stddef.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include "musl_common.h"

static int unix_addr(struct sockaddr_un *a, const char *path)
{
    memset(a, 0, sizeof(*a));
    a->sun_family = AF_UNIX;
    size_t n = strlen(path);
    memcpy(a->sun_path, path, n + 1);
    return (int)(offsetof(struct sockaddr_un, sun_path) + n + 1);
}

int main(void)
{
    musl_app_name = "musl-unix";
    mkdir("/home/ipctest", 0755);
    unlink("/home/ipctest/sock");
    unlink("/home/ipctest/dgram");
    unlink("/home/ipctest/cli");

    /* stream listener on a VFS path */
    int ls = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(ls >= 0, 1);
    struct sockaddr_un a;
    int alen = unix_addr(&a, "/home/ipctest/sock");
    CHECK(bind(ls, (struct sockaddr *)&a, alen) == 0, 2);
    struct stat st;
    CHECK(stat("/home/ipctest/sock", &st) == 0, 3);
    CHECK(listen(ls, 4) == 0, 4);
    /* second bind on same path: EADDRINUSE */
    int ls2 = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(bind(ls2, (struct sockaddr *)&a, alen) == -1 &&
              errno == EADDRINUSE,
          5);
    close(ls2);
    /* connect to missing path: ENOENT; to regular file: REFUSED */
    int cs = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un missing;
    int mlen = unix_addr(&missing, "/home/ipctest/nope");
    CHECK(connect(cs, (struct sockaddr *)&missing, mlen) == -1 &&
              errno == ENOENT,
          6);
    int fd = open("/home/ipctest/plain", O_CREAT | O_WRONLY, 0644);
    CHECK(fd >= 0, 7);
    close(fd);
    struct sockaddr_un plain;
    int plen = unix_addr(&plain, "/home/ipctest/plain");
    CHECK(connect(cs, (struct sockaddr *)&plain, plen) == -1 &&
              errno == ECONNREFUSED,
          8);
    /* malformed addresses */
    struct sockaddr_un bad;
    memset(&bad, 0, sizeof(bad));
    bad.sun_family = 99;
    CHECK(connect(cs, (struct sockaddr *)&bad, sizeof(bad)) == -1 &&
              errno == EAFNOSUPPORT,
          9);
    CHECK(connect(cs, (struct sockaddr *)&a, 1) == -1 &&
              errno == EINVAL,
          10);
    CHECK(socket(99, SOCK_STREAM, 0) == -1 &&
              errno == EAFNOSUPPORT,
          11);
    CHECK(socket(AF_UNIX, SOCK_SEQPACKET, 0) == -1 &&
              errno == EPROTOTYPE,
          12);

    printf("UNIX-STAGE-A\n"); fflush(stdout);
    /* real connect/accept + bidirectional data + names */
    printf("UNIX-A1\n"); fflush(stdout);
    CHECK(connect(cs, (struct sockaddr *)&a, alen) == 0, 13);
    struct sockaddr_un peer;
    socklen_t plen2 = sizeof(peer);
    int as = accept4(ls, (struct sockaddr *)&peer, &plen2,
                     SOCK_CLOEXEC);
    CHECK(as >= 0, 14);
    printf("UNIX-A2\n"); fflush(stdout);
    CHECK(send(cs, "hello", 5, 0) == 5, 15);
    char buf[64];
    CHECK(recv(as, buf, sizeof(buf), 0) == 5 &&
              memcmp(buf, "hello", 5) == 0,
          16);
    CHECK(send(as, "world!", 6, MSG_NOSIGNAL) == 6, 17);
    CHECK(recv(cs, buf, 6, MSG_WAITALL) == 6 &&
              memcmp(buf, "world!", 6) == 0,
          18);
    printf("UNIX-A3\n"); fflush(stdout);
    struct sockaddr_un mine;
    socklen_t mlen2 = sizeof(mine);
    CHECK(getsockname(ls, (struct sockaddr *)&mine, &mlen2) == 0 &&
              strcmp(mine.sun_path, "/home/ipctest/sock") == 0,
          19);
    plen2 = sizeof(peer);
    CHECK(getpeername(cs, (struct sockaddr *)&peer, &plen2) == 0 &&
              strcmp(peer.sun_path, "/home/ipctest/sock") == 0,
          20);
    printf("UNIX-A4\n"); fflush(stdout);
    /* peek does not consume */
    CHECK(send(cs, "zz", 2, 0) == 2, 21);
    CHECK(recv(as, buf, 2, MSG_PEEK) == 2 && memcmp(buf, "zz", 2) == 0,
          22);
    CHECK(recv(as, buf, 2, 0) == 2, 23);
    printf("UNIX-A5\n"); fflush(stdout);
    /* shutdown WR: peer sees EOF after drain; send then EPIPE */
    CHECK(shutdown(cs, SHUT_WR) == 0, 24);
    CHECK(recv(as, buf, sizeof(buf), 0) == 0, 25);
    CHECK(send(cs, "x", 1, MSG_NOSIGNAL) == -1 && errno == EPIPE,
          26);
    printf("UNIX-A6\n"); fflush(stdout);
    close(cs);
    close(as);

    printf("UNIX-STAGE-B\n"); fflush(stdout);
    /* fork peer: child connects, parent accepts and echoes */
    pid_t pid = fork();
    CHECK(pid >= 0, 27);
    if (pid == 0) {
        int c = socket(AF_UNIX, SOCK_STREAM, 0);
        if (c < 0 || connect(c, (struct sockaddr *)&a, alen) != 0)
            _exit(90);
        if (send(c, "ping", 4, 0) != 4)
            _exit(91);
        char b[4];
        if (recv(c, b, 4, MSG_WAITALL) != 4 ||
            memcmp(b, "pong", 4) != 0)
            _exit(92);
        _exit(0);
    }
    int as2 = accept(ls, NULL, NULL);
    CHECK(as2 >= 0, 28);
    CHECK(recv(as2, buf, 4, MSG_WAITALL) == 4 &&
              memcmp(buf, "ping", 4) == 0,
          29);
    CHECK(send(as2, "pong", 4, 0) == 4, 30);
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
              WEXITSTATUS(status) == 0,
          31);
    close(as2);

    printf("UNIX-STAGE-C\n"); fflush(stdout);
    /* permission: chmod 000 socket file denies connect (EACCES)
     * for uid 1000; restore and connect works again */
    CHECK(chmod("/home/ipctest/sock", 0000) == 0, 32);
    int cs2 = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(connect(cs2, (struct sockaddr *)&a, alen) == -1 &&
              errno == EACCES,
          33);
    CHECK(chmod("/home/ipctest/sock", 0777) == 0, 34);
    CHECK(connect(cs2, (struct sockaddr *)&a, alen) == 0, 35);
    int as3 = accept(ls, NULL, NULL);
    CHECK(as3 >= 0, 36);
    close(cs2);
    close(as3);

    printf("UNIX-STAGE-D\n"); fflush(stdout);
    /* unlink: path gone, connect ENOENT, rebind works, old
     * listener still accepts on its (now unnamed) socket only
     * via already-queued connections */
    CHECK(unlink("/home/ipctest/sock") == 0, 37);
    int cs3 = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(connect(cs3, (struct sockaddr *)&a, alen) == -1 &&
              errno == ENOENT,
          38);
    close(cs3);
    close(ls);
    int ls3 = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(bind(ls3, (struct sockaddr *)&a, alen) == 0, 39);
    CHECK(listen(ls3, 2) == 0, 40);
    close(ls3);
    unlink("/home/ipctest/sock");

    printf("UNIX-STAGE-E\n"); fflush(stdout);
    /* abstract namespace stream */
    int als = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un ab;
    memset(&ab, 0, sizeof(ab));
    ab.sun_family = AF_UNIX;
    memcpy(ab.sun_path + 1, "tushi-abstract", 14);
    int ablen = (int)offsetof(struct sockaddr_un, sun_path) + 15;
    CHECK(bind(als, (struct sockaddr *)&ab, ablen) == 0, 41);
    CHECK(listen(als, 2) == 0, 42);
    int acs = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(connect(acs, (struct sockaddr *)&ab, ablen) == 0, 43);
    int aas = accept(als, NULL, NULL);
    CHECK(aas >= 0, 44);
    CHECK(send(acs, "abs", 3, 0) == 3, 45);
    CHECK(recv(aas, buf, 3, MSG_WAITALL) == 3 &&
              memcmp(buf, "abs", 3) == 0,
          46);
    close(acs);
    close(aas);
    close(als);

    printf("UNIX-STAGE-F\n"); fflush(stdout);
    /* dgram: bound pair, sendto/recvfrom with source path */
    int ds = socket(AF_UNIX, SOCK_DGRAM, 0);
    struct sockaddr_un da;
    int dalen = unix_addr(&da, "/home/ipctest/dgram");
    CHECK(bind(ds, (struct sockaddr *)&da, dalen) == 0, 47);
    int dc = socket(AF_UNIX, SOCK_DGRAM, 0);
    struct sockaddr_un ca;
    int calen = unix_addr(&ca, "/home/ipctest/cli");
    CHECK(bind(dc, (struct sockaddr *)&ca, calen) == 0, 48);
    CHECK(sendto(dc, "dgram1", 6, 0, (struct sockaddr *)&da,
                 dalen) == 6,
          49);
    struct sockaddr_un from;
    socklen_t flen = sizeof(from);
    CHECK(recvfrom(ds, buf, sizeof(buf), 0,
                   (struct sockaddr *)&from, &flen) == 6 &&
              memcmp(buf, "dgram1", 6) == 0 &&
              strcmp(from.sun_path, "/home/ipctest/cli") == 0,
          50);
    /* reply to the source address */
    CHECK(sendto(ds, "reply", 5, 0, (struct sockaddr *)&from,
                 flen) == 5,
          51);
    CHECK(recv(dc, buf, sizeof(buf), 0) == 5 &&
              memcmp(buf, "reply", 5) == 0,
          52);
    /* connected dgram + truncation + MSG_TRUNC */
    CHECK(connect(dc, (struct sockaddr *)&da, dalen) == 0, 53);
    CHECK(send(dc, "0123456789", 10, 0) == 10, 54);
    CHECK(recv(ds, buf, 4, MSG_TRUNC) == 10 &&
              memcmp(buf, "0123", 4) == 0,
          55);
    /* oversize datagram: EMSGSIZE (declared 1024 cap) */
    static char big[2048];
    memset(big, 'b', sizeof(big));
    CHECK(send(dc, big, sizeof(big), 0) == -1 &&
              errno == EMSGSIZE,
          56);
    /* nonblocking empty recv: EAGAIN; poll integration */
    int nb = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK, 0);
    struct sockaddr_un na;
    int nalen = unix_addr(&na, "/home/ipctest/cli");
    (void)nalen;
    CHECK(recv(nb, buf, sizeof(buf), 0) == -1 && errno == EAGAIN,
          57);
    struct pollfd pfd = {ds, POLLIN, 0};
    CHECK(poll(&pfd, 1, 0) == 0, 58);
    CHECK(send(dc, "p", 1, 0) == 1, 59);
    CHECK(poll(&pfd, 1, 1000) == 1 && (pfd.revents & POLLIN), 60);
    CHECK(recv(ds, buf, sizeof(buf), 0) == 1, 61);
    close(nb);
    close(dc);
    close(ds);

    printf("UNIX-STAGE-G\n"); fflush(stdout);
    /* Audit swarm2 G regressions: pathname identity+perms. */
    /* (1) dgram sendto honours socket-file write permission.
     * Stage F bound this path and close() leaves the socket
     * file (Linux): unlink before rebinding, else EADDRINUSE. */
    unlink("/home/ipctest/dgram");
    int gs = socket(AF_UNIX, SOCK_DGRAM, 0);
    struct sockaddr_un ga;
    int galen = unix_addr(&ga, "/home/ipctest/dgram");
    CHECK(bind(gs, (struct sockaddr *)&ga, galen) == 0, 62);
    CHECK(chmod("/home/ipctest/dgram", 0000) == 0, 63);
    int gc = socket(AF_UNIX, SOCK_DGRAM, 0);
    CHECK(sendto(gc, "no", 2, 0, (struct sockaddr *)&ga,
                 galen) == -1 && errno == EACCES,
          64);
    CHECK(chmod("/home/ipctest/dgram", 0777) == 0, 65);
    CHECK(sendto(gc, "ok", 2, 0, (struct sockaddr *)&ga,
                 galen) == 2,
          66);
    CHECK(recv(gs, buf, sizeof(buf), 0) == 2, 67);
    close(gc);
    close(gs);
    unlink("/home/ipctest/dgram");
    /* (2) bind on a dangling symlink: EADDRINUSE, and the link
     * target is NOT created. */
    unlink("/home/ipctest/link");
    unlink("/home/ipctest/target");
    CHECK(symlink("/home/ipctest/target", "/home/ipctest/link") == 0,
          68);
    int bs = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un ba;
    int balen = unix_addr(&ba, "/home/ipctest/link");
    CHECK(bind(bs, (struct sockaddr *)&ba, balen) == -1 &&
              errno == EADDRINUSE,
          69);
    CHECK(stat("/home/ipctest/target", &st) == -1 &&
              errno == ENOENT,
          70);
    close(bs);
    unlink("/home/ipctest/link");
    /* (3) replaced socket file cannot inherit the listener:
     * chmod 000 + unlink + fresh 0777 plain file at the path
     * must NOT connect (identity inode+generation mismatch). */
    int rs = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un ra;
    int ralen = unix_addr(&ra, "/home/ipctest/sock");
    CHECK(bind(rs, (struct sockaddr *)&ra, ralen) == 0, 71);
    CHECK(listen(rs, 2) == 0, 72);
    CHECK(chmod("/home/ipctest/sock", 0000) == 0, 73);
    CHECK(unlink("/home/ipctest/sock") == 0, 74);
    fd = open("/home/ipctest/sock", O_CREAT | O_WRONLY, 0777);
    CHECK(fd >= 0, 75);
    close(fd);
    int rc2 = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(connect(rc2, (struct sockaddr *)&ra, ralen) == -1 &&
              errno == ECONNREFUSED,
          76);
    close(rc2);
    close(rs);
    unlink("/home/ipctest/sock");
    /* (4) connect through a symlink to a real socket works. */
    int ss = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(bind(ss, (struct sockaddr *)&ra, ralen) == 0, 77);
    CHECK(listen(ss, 2) == 0, 78);
    CHECK(symlink("/home/ipctest/sock", "/home/ipctest/link") == 0,
          79);
    int sc = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un sa;
    int salen = unix_addr(&sa, "/home/ipctest/link");
    CHECK(connect(sc, (struct sockaddr *)&sa, salen) == 0, 80);
    int sas = accept(ss, NULL, NULL);
    CHECK(sas >= 0, 81);
    close(sc);
    close(sas);
    close(ss);
    unlink("/home/ipctest/link");
    unlink("/home/ipctest/sock");

    unlink("/home/ipctest/dgram");
    unlink("/home/ipctest/cli");
    unlink("/home/ipctest/plain");
    rmdir("/home/ipctest");

    printf("MUSL-UNIX-OK\n");
    fflush(stdout);
    return 49;
}
