/* musl-timestamps: real TushiFS atime/mtime/ctime proof.
 * utimensat/futimens/utimes/utime set/get exact times,
 * UTIME_NOW/UTIME_OMIT, symlink NOFOLLOW, Linux permission
 * rules (explicit = owner only EPERM, now = write-or-owner
 * EACCES), stat/statx reporting, relatime, parent-dir and
 * rename stamps, realtime coherence. Runs as uid/gid 1000;
 * /tmp/rootfile (0644 root) and /tmp/rootwrite (0666 root)
 * are planted by the M6 self-test. Exit 55, marker
 * MUSL-TIMESTAMPS-OK. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>
#include "musl_common.h"

#ifndef UTIME_OMIT
#define UTIME_OMIT ((1L << 30) - 2)
#endif
#ifndef UTIME_NOW
#define UTIME_NOW ((1L << 30) - 1)
#endif
#ifndef AT_EMPTY_PATH
#define AT_EMPTY_PATH 0x1000
#endif

static void sleep_ms(int ms)
{
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

static int ts_cmp(struct timespec a, struct timespec b)
{
    if (a.tv_sec != b.tv_sec)
        return a.tv_sec < b.tv_sec ? -1 : 1;
    if (a.tv_nsec != b.tv_nsec)
        return a.tv_nsec < b.tv_nsec ? -1 : 1;
    return 0;
}

static struct timespec realtime_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ts;
}

/* |t - now| <= 2 s and t not in the future by more than a tick. */
static int ts_is_now(struct timespec t)
{
    struct timespec now = realtime_now();
    return t.tv_sec > 1700000000 && t.tv_sec <= now.tv_sec + 1 &&
           now.tv_sec - t.tv_sec <= 2;
}

int main(void)
{
    musl_app_name = "musl-timestamps";
    const char *dir = "/home/ts-test";
    char path[128];
    struct stat st, st2;
    struct timespec ts[2];

    /* Clean slate (a previous boot may have left files). */
    const char *names[] = {"f", "target", "link", "g", "h", NULL};
    for (int i = 0; names[i]; i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        unlink(path);
    }
    rmdir(dir);
    CHECK(mkdir(dir, 0755) == 0, 1);
    snprintf(path, sizeof(path), "%s/f", dir);

    /* Realtime is sane and never steps backwards. */
    struct timespec prev = realtime_now();
    CHECK(prev.tv_sec > 1700000000, 2);
    for (int i = 0; i < 200; i++) {
        struct timespec cur = realtime_now();
        CHECK(ts_cmp(cur, prev) >= 0, 3);
        prev = cur;
    }

    /* Create+write stamps mtime/ctime/atime at now. */
    struct timespec before = realtime_now();
    int fd = open(path, O_CREAT | O_RDWR, 0644);
    CHECK(fd >= 0, 4);
    CHECK(write(fd, "data", 4) == 4, 5);
    CHECK(fstat(fd, &st) == 0, 6);
    CHECK(ts_cmp(st.st_mtim, before) >= 0 && ts_is_now(st.st_mtim), 7);
    CHECK(ts_is_now(st.st_atim) && ts_is_now(st.st_ctim), 8);
    CHECK(st.st_mtim.tv_nsec >= 0 && st.st_mtim.tv_nsec < 1000000000L,
          9);

    /* A later write moves mtime strictly forward (10 ms grain,
     * 30 ms sleep). */
    struct timespec old_mtime = st.st_mtim;
    sleep_ms(30);
    CHECK(write(fd, "more", 4) == 4, 10);
    CHECK(fstat(fd, &st) == 0 && ts_cmp(st.st_mtim, old_mtime) > 0,
          11);

    /* Explicit utimensat: exact a/m, ctime moves to now. */
    ts[0] = (struct timespec){900000000, 123456789};
    ts[1] = (struct timespec){1000000000, 42};
    CHECK(utimensat(AT_FDCWD, path, ts, 0) == 0, 12);
    CHECK(stat(path, &st) == 0, 13);
    CHECK(st.st_atim.tv_sec == 900000000 &&
          st.st_atim.tv_nsec == 123456789, 14);
    CHECK(st.st_mtim.tv_sec == 1000000000 && st.st_mtim.tv_nsec == 42,
          15);
    CHECK(ts_is_now(st.st_ctim), 16);

    /* UTIME_OMIT keeps one field; both OMIT changes nothing,
     * ctime included. */
    ts[0] = (struct timespec){950000000, 7};
    ts[1] = (struct timespec){0, UTIME_OMIT};
    CHECK(utimensat(AT_FDCWD, path, ts, 0) == 0, 17);
    CHECK(stat(path, &st) == 0 && st.st_atim.tv_sec == 950000000 &&
          st.st_mtim.tv_sec == 1000000000, 18);
    struct timespec ctime_before = st.st_ctim;
    ts[0] = (struct timespec){0, UTIME_OMIT};
    ts[1] = (struct timespec){0, UTIME_OMIT};
    CHECK(utimensat(AT_FDCWD, path, ts, 0) == 0, 19);
    CHECK(stat(path, &st) == 0 &&
          ts_cmp(st.st_ctim, ctime_before) == 0 &&
          st.st_atim.tv_sec == 950000000, 20);

    /* UTIME_NOW and NULL times both set to now. */
    ts[0] = (struct timespec){0, UTIME_NOW};
    ts[1] = (struct timespec){0, UTIME_NOW};
    CHECK(utimensat(AT_FDCWD, path, ts, 0) == 0, 21);
    CHECK(stat(path, &st) == 0 && ts_is_now(st.st_atim) &&
          ts_is_now(st.st_mtim), 22);
    ts[0] = (struct timespec){900000000, 0};
    ts[1] = (struct timespec){900000000, 0};
    CHECK(utimensat(AT_FDCWD, path, ts, 0) == 0, 23);
    CHECK(utimensat(AT_FDCWD, path, NULL, 0) == 0, 24);
    CHECK(stat(path, &st) == 0 && ts_is_now(st.st_mtim), 25);

    /* futimens on the fd, and utimensat AT_EMPTY_PATH. */
    ts[0] = (struct timespec){910000000, 1};
    ts[1] = (struct timespec){920000000, 2};
    CHECK(futimens(fd, ts) == 0, 26);
    CHECK(fstat(fd, &st) == 0 && st.st_atim.tv_sec == 910000000 &&
          st.st_mtim.tv_sec == 920000000 && st.st_mtim.tv_nsec == 2,
          27);
    ts[0] = (struct timespec){930000000, 3};
    ts[1] = (struct timespec){940000000, 4};
    CHECK(utimensat(fd, "", ts, AT_EMPTY_PATH) == 0, 28);
    CHECK(fstat(fd, &st) == 0 && st.st_mtim.tv_sec == 940000000, 29);
    close(fd);

    /* Legacy utimes (timeval) and utime (seconds) are real. */
    struct timeval tv[2] = {{960000000, 123456}, {970000000, 654321}};
    CHECK(utimes(path, tv) == 0, 30);
    CHECK(stat(path, &st) == 0 && st.st_atim.tv_sec == 960000000 &&
          st.st_atim.tv_nsec == 123456000 &&
          st.st_mtim.tv_sec == 970000000 &&
          st.st_mtim.tv_nsec == 654321000, 31);
    struct utimbuf ub = {980000000, 990000000};
    CHECK(utime(path, &ub) == 0, 32);
    CHECK(stat(path, &st) == 0 && st.st_atim.tv_sec == 980000000 &&
          st.st_mtim.tv_sec == 990000000 && st.st_mtim.tv_nsec == 0,
          33);
    CHECK(utimes(path, NULL) == 0 && stat(path, &st) == 0 &&
          ts_is_now(st.st_mtim), 34);

    /* Errno honesty. */
    ts[0] = (struct timespec){0, 1000000000L};
    ts[1] = (struct timespec){0, UTIME_OMIT};
    errno = 0;
    CHECK(utimensat(AT_FDCWD, path, ts, 0) == -1 && errno == EINVAL,
          35);
    ts[0] = (struct timespec){0, -2};
    errno = 0;
    CHECK(utimensat(AT_FDCWD, path, ts, 0) == -1 && errno == EINVAL,
          36);
    errno = 0;
    CHECK(utimensat(AT_FDCWD, path, NULL, 0x4000) == -1 &&
          errno == EINVAL, 37);
    errno = 0;
    CHECK(utimensat(AT_FDCWD, "/home/ts-test/nope", NULL, 0) == -1 &&
          errno == ENOENT, 38);
    errno = 0;
    CHECK(futimens(31, NULL) == -1 && errno == EBADF, 39);
    errno = 0;
    CHECK(syscall(SYS_utimensat, (long)AT_FDCWD, NULL, NULL, 0) ==
              -1 &&
          errno == EINVAL, 40);

    /* Symlink: NOFOLLOW sets the link, follow sets the target. */
    char target[128], link[128];
    snprintf(target, sizeof(target), "%s/target", dir);
    snprintf(link, sizeof(link), "%s/link", dir);
    fd = open(target, O_CREAT | O_WRONLY, 0644);
    CHECK(fd >= 0 && write(fd, "t", 1) == 1, 41);
    close(fd);
    CHECK(symlink(target, link) == 0, 42);
    ts[0] = (struct timespec){800000000, 5};
    ts[1] = (struct timespec){810000000, 6};
    CHECK(utimensat(AT_FDCWD, link, ts, AT_SYMLINK_NOFOLLOW) == 0,
          43);
    CHECK(lstat(link, &st) == 0 && st.st_mtim.tv_sec == 810000000 &&
          st.st_atim.tv_sec == 800000000, 44);
    CHECK(stat(target, &st) == 0 && ts_is_now(st.st_mtim), 45);
    ts[0] = (struct timespec){820000000, 0};
    ts[1] = (struct timespec){830000000, 0};
    CHECK(utimensat(AT_FDCWD, link, ts, 0) == 0, 46);
    CHECK(stat(target, &st) == 0 && st.st_mtim.tv_sec == 830000000,
          47);
    CHECK(lstat(link, &st) == 0 && st.st_mtim.tv_sec == 810000000,
          48);

    /* Directory times via path and fd. */
    ts[0] = (struct timespec){840000000, 0};
    ts[1] = (struct timespec){850000000, 0};
    CHECK(utimensat(AT_FDCWD, dir, ts, 0) == 0, 49);
    CHECK(stat(dir, &st) == 0 && st.st_mtim.tv_sec == 850000000, 50);
    int dfd = open(dir, O_RDONLY | O_DIRECTORY);
    CHECK(dfd >= 0 && futimens(dfd, NULL) == 0, 51);
    CHECK(fstat(dfd, &st) == 0 && ts_is_now(st.st_mtim), 52);
    close(dfd);

    /* Permission rules. /etc/motd: root-owned 0644. */
    ts[0] = (struct timespec){900000000, 0};
    ts[1] = (struct timespec){900000000, 0};
    errno = 0;
    CHECK(utimensat(AT_FDCWD, "/etc/motd", ts, 0) == -1 &&
          errno == EPERM, 53);
    errno = 0;
    CHECK(utimensat(AT_FDCWD, "/etc/motd", NULL, 0) == -1 &&
          errno == EACCES, 54);
    /* /tmp/rootwrite: root-owned 0666 (planted by M6). */
    CHECK(stat("/tmp/rootwrite", &st) == 0 && st.st_uid == 0, 55);
    errno = 0;
    CHECK(utimensat(AT_FDCWD, "/tmp/rootwrite", ts, 0) == -1 &&
          errno == EPERM, 56);
    CHECK(utimensat(AT_FDCWD, "/tmp/rootwrite", NULL, 0) == 0, 57);
    CHECK(stat("/tmp/rootwrite", &st) == 0 && ts_is_now(st.st_mtim),
          58);
    /* Own read-only file: owner may set explicit and now. */
    CHECK(chmod(path, 0444) == 0, 59);
    CHECK(utimensat(AT_FDCWD, path, ts, 0) == 0, 60);
    CHECK(utimensat(AT_FDCWD, path, NULL, 0) == 0, 61);
    CHECK(chmod(path, 0644) == 0, 62);

    /* statx: mask advertises a/m/c, not btime; values match. */
    ts[0] = (struct timespec){860000000, 11};
    ts[1] = (struct timespec){870000000, 22};
    CHECK(utimensat(AT_FDCWD, path, ts, 0) == 0, 63);
    struct {
        uint32_t mask, blksize;
        uint64_t attributes;
        uint32_t nlink, uid, gid;
        uint16_t mode;
        uint16_t spare0;
        uint64_t ino, size, blocks, attr_mask;
        struct { int64_t sec; uint32_t nsec; int32_t pad; } atime;
        struct { int64_t sec; uint32_t nsec; int32_t pad; } btime;
        struct { int64_t sec; uint32_t nsec; int32_t pad; } ctime;
        struct { int64_t sec; uint32_t nsec; int32_t pad; } mtime;
        uint32_t rdev_major, rdev_minor, dev_major, dev_minor;
        uint64_t mnt_id;
        uint32_t dio_mem, dio_off;
        uint64_t spare[12];
    } sx;
    memset(&sx, 0, sizeof(sx));
    CHECK(syscall(SYS_statx, AT_FDCWD, path, 0, 0xfff, &sx) == 0,
          64);
    CHECK((sx.mask & 0x20) && (sx.mask & 0x40) && (sx.mask & 0x80),
          65);
    CHECK(!(sx.mask & 0x800), 66); /* no STATX_BTIME stored */
    CHECK(sx.atime.sec == 860000000 && sx.atime.nsec == 11 &&
          sx.mtime.sec == 870000000 && sx.mtime.nsec == 22, 67);
    CHECK(stat(path, &st) == 0 && sx.ctime.sec == st.st_ctim.tv_sec,
          68);

    /* relatime: stale atime bumps on read, fresh one does not.
     * The sleep before the first read is load-bearing (PR #19
     * round 3, check 74 intermittent in CI): utimensat stamps
     * ctime=now, and Linux relatime bumps atime while
     * atime <= mtime OR atime <= ctime (equality included).
     * Without the sleep the first read can land in the same
     * 10 ms realtime tick as the utimensat, leaving the bumped
     * atime == ctime, so the second read correctly bumps it
     * again and check 74 fails -- phase-dependent, not a
     * kernel bug. Sleeping 30 ms (3 ticks, same grain argument
     * as checks 11/77/79) makes the bumped atime strictly
     * greater than ctime, which check 72 now asserts, so the
     * fresh-atime precondition of check 74 is deterministic.
     * The equality case itself is pinned deterministically
     * with a fake clock in tests/host/test_tushifs.c. */
    ts[0] = (struct timespec){1000000000, 0};
    ts[1] = (struct timespec){1100000000, 0};
    CHECK(utimensat(AT_FDCWD, path, ts, 0) == 0, 69);
    sleep_ms(30);
    fd = open(path, O_RDONLY);
    CHECK(fd >= 0, 70);
    char buf[16];
    CHECK(read(fd, buf, sizeof(buf)) > 0, 71);
    close(fd);
    CHECK(stat(path, &st) == 0 && ts_is_now(st.st_atim) &&
          ts_cmp(st.st_atim, st.st_ctim) > 0 &&
          ts_cmp(st.st_atim, st.st_mtim) > 0,
          72);
    struct timespec atime1 = st.st_atim;
    sleep_ms(30);
    fd = open(path, O_RDONLY);
    CHECK(fd >= 0 && read(fd, buf, sizeof(buf)) > 0, 73);
    close(fd);
    CHECK(stat(path, &st) == 0 && ts_cmp(st.st_atim, atime1) == 0,
          74);

    /* Parent dir mtime moves on create and unlink. */
    CHECK(stat(dir, &st) == 0, 75);
    old_mtime = st.st_mtim;
    sleep_ms(30);
    char g[128];
    snprintf(g, sizeof(g), "%s/g", dir);
    fd = open(g, O_CREAT | O_WRONLY, 0644);
    CHECK(fd >= 0, 76);
    close(fd);
    CHECK(stat(dir, &st) == 0 && ts_cmp(st.st_mtim, old_mtime) > 0,
          77);
    old_mtime = st.st_mtim;
    sleep_ms(30);
    CHECK(unlink(g) == 0, 78);
    CHECK(stat(dir, &st) == 0 && ts_cmp(st.st_mtim, old_mtime) > 0,
          79);

    /* Rename moves ctime, keeps mtime. */
    ts[0] = (struct timespec){880000000, 0};
    ts[1] = (struct timespec){890000000, 0};
    CHECK(utimensat(AT_FDCWD, path, ts, 0) == 0, 80);
    char h[128];
    snprintf(h, sizeof(h), "%s/h", dir);
    CHECK(rename(path, h) == 0, 81);
    CHECK(stat(h, &st) == 0 && st.st_mtim.tv_sec == 890000000 &&
          ts_is_now(st.st_ctim), 82);

    /* Truncate to the same size still moves mtime (Linux). */
    CHECK(stat(h, &st) == 0, 83);
    CHECK(truncate(h, st.st_size) == 0, 84);
    CHECK(stat(h, &st2) == 0 && ts_is_now(st2.st_mtim), 85);

    /* futimens through an O_PATH fd (Linux allows it). */
    int pfd = open(h, O_PATH);
    CHECK(pfd >= 0, 87);
    ts[0] = (struct timespec){895000000, 0};
    ts[1] = (struct timespec){896000000, 0};
    CHECK(futimens(pfd, ts) == 0, 88);
    close(pfd);
    CHECK(stat(h, &st) == 0 && st.st_mtim.tv_sec == 896000000, 89);

    /* Cleanup. */
    unlink(h);
    unlink(link);
    unlink(target);
    CHECK(rmdir(dir) == 0, 90);

    printf("MUSL-TIMESTAMPS-OK\n");
    fflush(stdout);
    return 55;
}
