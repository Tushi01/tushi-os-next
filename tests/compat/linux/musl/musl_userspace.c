/* musl-userspace (M14): FHS layout, /dev devices, /proc real
 * data, true symlinks (follow/lstat/readlink/O_NOFOLLOW/ELOOP),
 * sticky /tmp. Spawned from /usr/bin by the M6 self-test with
 * argv "musl-userspace m14arg"; exit 46. The kernel self-test
 * plants root-owned /tmp/rootfile for the sticky checks. */
#include "musl_common.h"
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <sys/sysmacros.h>
#include <pthread.h>

static void *self_link_thread(void *arg)
{
    /* /proc/self is the tgid even from a non-leader thread. */
    char lb[32], expect[16];
    int ln = readlink("/proc/self", lb, sizeof(lb) - 1);
    if (ln <= 0)
        return (void *)1;
    lb[ln] = 0;
    snprintf(expect, sizeof(expect), "%d", getpid());
    return strcmp(lb, expect) == 0 ? NULL : (void *)1;
    (void)arg;
}
static int read_all(const char *path, char *buf, int cap)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    int n = 0, r;
    while (n < cap - 1 && (r = read(fd, buf + n, cap - 1 - n)) > 0)
        n += r;
    close(fd);
    buf[n] = 0;
    return n;
}

int main(int argc, char **argv)
{
    musl_app_name = "musl-userspace";
    char buf[2048];
    struct stat st;

    if (argc > 1 && strcmp(argv[1], "child") == 0) {
        /* Exec'd through a symlink: cmdline must show it. */
        int n = read_all("/proc/self/cmdline", buf, sizeof(buf));
        CHECK(n > 0 && strstr(buf, "musl-userspace") != NULL, 90);
        CHECK(memchr(buf, 0, n) != NULL &&
              strstr(buf + strlen(buf) + 1, "child") != NULL, 91);
        printf("MUSL-USERSPACE-CHILD-OK\n");
        fflush(stdout);
        return 46;
    }
    CHECK(argc > 1 && strcmp(argv[1], "m14arg") == 0, 1);

    /* FHS skeleton */
    const char *dirs[] = {"/bin", "/usr/bin", "/usr/lib", "/lib",
                          "/etc", "/tmp", "/var", "/var/tmp",
                          "/dev", "/proc", "/run", "/run/user",
                          "/home", "/root"};
    for (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++)
        CHECK(stat(dirs[i], &st) == 0 && S_ISDIR(st.st_mode),
              2);
    CHECK(stat("/tmp", &st) == 0 &&
          (st.st_mode & 01777) == 01777, 3); /* sticky */
    CHECK(access("/usr/bin/musl-userspace", X_OK) == 0, 4);
    CHECK(read_all("/etc/passwd", buf, sizeof(buf)) > 0 &&
          strstr(buf, "root:x:0:0:") != NULL &&
          strstr(buf, "tushi:x:1000:1000:") != NULL, 5);
    CHECK(read_all("/etc/group", buf, sizeof(buf)) > 0 &&
          strstr(buf, "tushi:x:1000:") != NULL, 6);
    CHECK(read_all("/etc/resolv.conf", buf, sizeof(buf)) > 0, 7);
    /* Seeded symlinks follow. */
    char linkbuf[128];
    int ln = readlink("/usr/bin/sh", linkbuf, sizeof(linkbuf) - 1);
    CHECK(ln > 0, 8);
    linkbuf[ln] = 0;
    CHECK(strcmp(linkbuf, "../../bin/sh") == 0, 9);
    CHECK(stat("/usr/bin/sh", &st) == 0 && S_ISREG(st.st_mode) &&
          (st.st_mode & 0111) != 0, 10);
    CHECK(lstat("/usr/lib/libc.so", &st) == 0 &&
          S_ISLNK(st.st_mode), 11);
    CHECK(stat("/usr/lib/libc.so", &st) == 0 && st.st_size > 0,
          12);

    /* /dev semantics */
    int fd = open("/dev/zero", O_RDWR);
    CHECK(fd >= 0, 13);
    memset(buf, 0x5a, 64);
    CHECK(read(fd, buf, 64) == 64, 14);
    for (int i = 0; i < 64; i++)
        CHECK(buf[i] == 0, 15);
    CHECK(write(fd, "x", 1) == 1 && lseek(fd, 0, SEEK_SET) == 0,
          16);
    struct pollfd pfd = {fd, POLLIN, 0};
    CHECK(poll(&pfd, 1, 0) == 1 && (pfd.revents & POLLIN), 17);
    CHECK(pread(fd, buf, 8, 100) == 8 && buf[0] == 0, 18);
    close(fd);
    CHECK(stat("/dev/zero", &st) == 0 && S_ISCHR(st.st_mode) &&
          major(st.st_rdev) == 1 && minor(st.st_rdev) == 5, 19);

    fd = open("/dev/null", O_RDWR);
    CHECK(fd >= 0 && read(fd, buf, 8) == 0, 20); /* EOF */
    CHECK(write(fd, "discard", 7) == 7, 21);
    CHECK(pwrite(fd, "x", 1, 0) == 1, 22);
    CHECK(ftruncate(fd, 0) == 0, 23);
    errno = 0;
    CHECK(fsync(fd) == -1 && errno == EINVAL, 24);
    close(fd);
    CHECK(truncate("/dev/null", 0) == 0, 25);
    CHECK(access("/dev/null", R_OK | W_OK) == 0, 26);

    fd = open("/dev/full", O_RDWR);
    CHECK(fd >= 0, 27);
    memset(buf, 0x5a, 8);
    CHECK(read(fd, buf, 8) == 8 && buf[0] == 0, 28);
    errno = 0;
    CHECK(write(fd, "x", 1) == -1 && errno == ENOSPC, 29);
    close(fd);

    const char *rdevs[] = {"/dev/random", "/dev/urandom"};
    for (int i = 0; i < 2; i++) {
        fd = open(rdevs[i], O_RDONLY);
        CHECK(fd >= 0, 30);
        memset(buf, 0, 32);
        CHECK(read(fd, buf, 32) == 32, 31);
        int any = 0;
        for (int j = 0; j < 32; j++)
            any |= buf[j];
        CHECK(any != 0, 32);
        close(fd);
    }

    /* /dev/tty is the serial console: winsize real, termios
     * absent (TCGETS ENOTTY; musl isatty probes winsize, true), not seekable. */
    CHECK(stat("/dev/tty", &st) == 0 && S_ISCHR(st.st_mode) &&
          major(st.st_rdev) == 5 && minor(st.st_rdev) == 0, 33);
    fd = open("/dev/tty", O_RDWR | O_NONBLOCK);
    CHECK(fd >= 0, 34);
    errno = 0;
    CHECK(read(fd, buf, 1) == -1 && errno == EAGAIN, 35);
    struct winsize { unsigned short r, c, x, y; } ws;
    CHECK(ioctl(fd, TIOCGWINSZ, &ws) == 0 && ws.c == 80 &&
          ws.r == 24, 36);
    /* musl isatty probes TIOCGWINSZ: true. Termios (TCGETS)
     * still absent, honest ENOTTY. */
    CHECK(isatty(fd) == 1, 37);
    errno = 0;
    CHECK(ioctl(fd, 0x5401, buf) == -1 && errno == ENOTTY, 137);
    errno = 0;
    CHECK(lseek(fd, 0, SEEK_SET) == -1 && errno == ESPIPE, 38);
    CHECK(write(fd, "MUSL-USERSPACE-TTY\n", 19) == 19, 39);
    close(fd);

    /* /proc real data */
    int n = read_all("/proc/self/cmdline", buf, sizeof(buf));
    CHECK(n > 0 && strcmp(buf, "musl-userspace") == 0, 40);
    CHECK(strstr(buf + strlen(buf) + 1, "m14arg") != NULL, 41);
    ln = readlink("/proc/self", linkbuf, sizeof(linkbuf) - 1);
    CHECK(ln > 0, 42);
    linkbuf[ln] = 0;
    char pidstr[16];
    snprintf(pidstr, sizeof(pidstr), "%d", getpid());
    CHECK(strcmp(linkbuf, pidstr) == 0, 43);
    {
        pthread_t th;
        void *tres = (void *)1;
        CHECK(pthread_create(&th, NULL, self_link_thread,
                             NULL) == 0,
              143);
        CHECK(pthread_join(th, &tres) == 0 && tres == NULL, 143);
    }
    CHECK(lstat("/proc/self", &st) == 0 && S_ISLNK(st.st_mode),
          44);
    CHECK(stat("/proc/self", &st) == 0 && S_ISDIR(st.st_mode),
          45);
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/stat", getpid());
    CHECK(read_all(path, buf, sizeof(buf)) > 0, 46);
    int statpid = 0;
    CHECK(sscanf(buf, "%d", &statpid) == 1 &&
          statpid == getpid(), 47);
    CHECK(strstr(buf, "(musl-userspace)") != NULL, 48);
    CHECK(read_all("/proc/self/status", buf, sizeof(buf)) > 0 &&
          strstr(buf, "Name:") != NULL, 49);
    snprintf(pidstr, sizeof(pidstr), "Pid:\t%d", getpid());
    CHECK(strstr(buf, pidstr) != NULL, 50);
    CHECK(strstr(buf, "Uid:\t1000") != NULL, 51);
    CHECK(read_all("/proc/meminfo", buf, sizeof(buf)) > 0, 52);
    long total = 0, free_kb = -1;
    char *p = strstr(buf, "MemTotal:");
    CHECK(p && sscanf(p, "MemTotal: %ld", &total) == 1 &&
          total > 0, 53);
    p = strstr(buf, "MemFree:");
    CHECK(p && sscanf(p, "MemFree: %ld", &free_kb) == 1 &&
          free_kb >= 0 && free_kb <= total, 54);
    CHECK(read_all("/proc/cpuinfo", buf, sizeof(buf)) > 0 &&
          strstr(buf, "vendor_id") != NULL &&
          strstr(buf, "model name") != NULL, 55);
    CHECK(read_all("/proc/uptime", buf, sizeof(buf)) > 0, 56);
    double up = 0;
    CHECK(sscanf(buf, "%lf", &up) == 1 && up > 0, 57);
    CHECK(read_all("/proc/version", buf, sizeof(buf)) > 0 &&
          strstr(buf, "TushiOS") != NULL, 58);
    CHECK(read_all("/proc/mounts", buf, sizeof(buf)) > 0 &&
          strstr(buf, "tushifs / tushifs") != NULL &&
          strstr(buf, "proc /proc proc") != NULL, 59);
    char mtab[512];
    CHECK(read_all("/etc/mtab", mtab, sizeof(mtab)) > 0 &&
          strcmp(mtab, buf) == 0, 60); /* symlink to mounts */
    errno = 0;
    CHECK(open("/proc/meminfo", O_WRONLY) == -1 &&
          errno == EACCES, 61);
    errno = 0;
    CHECK(open("/proc/nuovo", O_CREAT | O_WRONLY, 0644) == -1 &&
          errno == EROFS, 62);
    errno = 0;
    CHECK(unlink("/dev/null") == -1 && errno == EROFS, 63);
    errno = 0;
    CHECK(mkdir("/proc/nuovo", 0755) == -1 && errno == EROFS,
          64);
    errno = 0;
    CHECK(access("/proc/meminfo", W_OK) == -1 &&
          errno == EACCES, 65);
    errno = 0;
    CHECK(stat("/proc/99999/stat", &st) == -1 &&
          errno == ENOENT, 66);

    /* ls /proc, /dev, /proc/self with d_type */
    DIR *d = opendir("/proc");
    CHECK(d != NULL, 67);
    int seen_self = 0, seen_meminfo = 0, seen_pid = 0;
    struct dirent *e;
    snprintf(pidstr, sizeof(pidstr), "%d", getpid());
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, "self") == 0)
            seen_self = e->d_type == DT_LNK;
        if (strcmp(e->d_name, "meminfo") == 0)
            seen_meminfo = e->d_type == DT_REG;
        if (strcmp(e->d_name, pidstr) == 0)
            seen_pid = e->d_type == DT_DIR;
    }
    closedir(d);
    CHECK(seen_self && seen_meminfo && seen_pid, 68);
    d = opendir("/dev");
    CHECK(d != NULL, 69);
    int seen_null = 0, seen_tty = 0;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, "null") == 0)
            seen_null = e->d_type == DT_CHR;
        if (strcmp(e->d_name, "tty") == 0)
            seen_tty = e->d_type == DT_CHR;
    }
    closedir(d);
    CHECK(seen_null && seen_tty, 70);
    d = opendir("/proc/self");
    CHECK(d != NULL, 71);
    int seen_cmdline = 0;
    while ((e = readdir(d)) != NULL)
        if (strcmp(e->d_name, "cmdline") == 0)
            seen_cmdline = 1;
    closedir(d);
    CHECK(seen_cmdline, 72);

    /* cwd + dirfd into the virtual trees */
    CHECK(chdir("/proc") == 0, 73);
    CHECK(read_all("self/cmdline", buf, sizeof(buf)) > 0 &&
          strcmp(buf, "musl-userspace") == 0, 74);
    char cwd[128];
    CHECK(getcwd(cwd, sizeof(cwd)) != NULL &&
          strcmp(cwd, "/proc") == 0, 75);
    CHECK(chdir("/dev") == 0, 76);
    fd = open("zero", O_RDONLY);
    CHECK(fd >= 0 && read(fd, buf, 4) == 4 && buf[0] == 0, 77);
    close(fd);
    CHECK(chdir("/") == 0, 78);
    int dfd = open("/proc", O_RDONLY | O_DIRECTORY);
    CHECK(dfd >= 0, 79);
    fd = openat(dfd, "self/status", O_RDONLY);
    CHECK(fd >= 0 && read(fd, buf, 5) == 5 &&
          memcmp(buf, "Name:", 5) == 0, 80);
    close(fd);
    close(dfd);

    /* True symlinks in /tmp */
    unlink("/tmp/us-file");
    unlink("/tmp/us-link");
    unlink("/tmp/us-rel");
    unlink("/tmp/us-dangle");
    unlink("/tmp/us-loop-a");
    unlink("/tmp/us-loop-b");
    unlink("/tmp/us-dirlink");
    unlink("/tmp/userspace-link");
    rmdir("/tmp/us-dir");
    fd = open("/tmp/us-file", O_CREAT | O_WRONLY, 0644);
    CHECK(fd >= 0 && write(fd, "contenuto", 9) == 9, 81);
    close(fd);
    CHECK(symlink("/tmp/us-file", "/tmp/us-link") == 0, 82);
    CHECK(read_all("/tmp/us-link", buf, sizeof(buf)) == 9 &&
          strcmp(buf, "contenuto") == 0, 83);
    CHECK(lstat("/tmp/us-link", &st) == 0 &&
          S_ISLNK(st.st_mode) && st.st_size == 12, 84);
    ln = readlink("/tmp/us-link", linkbuf, sizeof(linkbuf) - 1);
    CHECK(ln == 12, 85);
    linkbuf[ln] = 0;
    CHECK(strcmp(linkbuf, "/tmp/us-file") == 0, 86);
    errno = 0;
    CHECK(open("/tmp/us-link", O_RDONLY | O_NOFOLLOW) == -1 &&
          errno == ELOOP, 87);
    errno = 0;
    CHECK(symlink("/tmp/us-file", "/tmp/us-link") == -1 &&
          errno == EEXIST, 88);
    errno = 0;
    CHECK(readlink("/tmp/us-file", linkbuf, sizeof(linkbuf)) ==
              -1 &&
          errno == EINVAL, 89);
    CHECK(symlink("us-file", "/tmp/us-rel") == 0, 92);
    CHECK(read_all("/tmp/us-rel", buf, sizeof(buf)) == 9, 93);
    /* Dangling: lstat ok, stat ENOENT, O_CREAT makes target. */
    CHECK(symlink("/tmp/us-target", "/tmp/us-dangle") == 0, 94);
    unlink("/tmp/us-target");
    CHECK(lstat("/tmp/us-dangle", &st) == 0 &&
          S_ISLNK(st.st_mode), 95);
    errno = 0;
    CHECK(stat("/tmp/us-dangle", &st) == -1 &&
          errno == ENOENT, 96);
    fd = open("/tmp/us-dangle", O_CREAT | O_WRONLY, 0644);
    CHECK(fd >= 0 && write(fd, "ora", 3) == 3, 97);
    close(fd);
    CHECK(read_all("/tmp/us-target", buf, sizeof(buf)) == 3 &&
          strcmp(buf, "ora") == 0, 98);
    /* Loop: ELOOP on stat and open, lstat/readlink fine. */
    CHECK(symlink("/tmp/us-loop-b", "/tmp/us-loop-a") == 0, 99);
    CHECK(symlink("/tmp/us-loop-a", "/tmp/us-loop-b") == 0, 100);
    errno = 0;
    CHECK(stat("/tmp/us-loop-a", &st) == -1 && errno == ELOOP,
          101);
    errno = 0;
    CHECK(open("/tmp/us-loop-a", O_RDONLY) == -1 &&
          errno == ELOOP, 102);
    CHECK(lstat("/tmp/us-loop-a", &st) == 0 &&
          S_ISLNK(st.st_mode), 103);
    /* Directory symlink: traverse + chdir physical. */
    CHECK(mkdir("/tmp/us-dir", 0755) == 0, 104);
    fd = open("/tmp/us-dir/inner", O_CREAT | O_WRONLY, 0644);
    CHECK(fd >= 0 && write(fd, "dentro", 6) == 6, 105);
    close(fd);
    CHECK(symlink("/tmp/us-dir", "/tmp/us-dirlink") == 0, 106);
    CHECK(read_all("/tmp/us-dirlink/inner", buf,
                   sizeof(buf)) == 6 &&
          strcmp(buf, "dentro") == 0, 107);
    CHECK(chdir("/tmp/us-dirlink") == 0, 108);
    CHECK(getcwd(cwd, sizeof(cwd)) != NULL &&
          strcmp(cwd, "/tmp/us-dir") == 0, 109);
    CHECK(chdir("/") == 0, 110);
    /* Rename/unlink act on the link, target intact. */
    CHECK(rename("/tmp/us-link", "/tmp/us-link2") == 0, 111);
    CHECK(lstat("/tmp/us-link2", &st) == 0 &&
          S_ISLNK(st.st_mode), 112);
    CHECK(unlink("/tmp/us-link2") == 0, 113);
    CHECK(read_all("/tmp/us-file", buf, sizeof(buf)) == 9, 114);
    errno = 0;
    CHECK(link("/tmp/us-file", "/tmp/us-hard") == -1 &&
          errno == EPERM, 115); /* no hard links, honest */

    /* Sticky /tmp: root-owned file cannot be unlinked or
     * renamed over by uid 1000; own files can. */
    CHECK(stat("/tmp/rootfile", &st) == 0 &&
          st.st_uid == 0, 116);
    errno = 0;
    CHECK(unlink("/tmp/rootfile") == -1 && errno == EPERM, 117);
    errno = 0;
    CHECK(rename("/tmp/us-file", "/tmp/rootfile") == -1 &&
          errno == EPERM, 118);
    CHECK(unlink("/tmp/us-file") == 0, 119);

    /* Exec through a symlink. */
    CHECK(symlink("/usr/bin/musl-userspace",
                  "/tmp/userspace-link") == 0, 120);
    pid_t pid = fork();
    CHECK(pid >= 0, 121);
    if (pid == 0) {
        execl("/tmp/userspace-link", "musl-userspace", "child",
              (char *)NULL);
        _exit(99);
    }
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid, 122);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 46, 123);

    /* /var/tmp writable */
    fd = open("/var/tmp/us-var", O_CREAT | O_WRONLY, 0644);
    CHECK(fd >= 0, 124);
    close(fd);
    CHECK(unlink("/var/tmp/us-var") == 0, 125);

    unlink("/tmp/us-rel");
    unlink("/tmp/us-dangle");
    unlink("/tmp/us-target");
    unlink("/tmp/us-loop-a");
    unlink("/tmp/us-loop-b");
    unlink("/tmp/us-dirlink");
    unlink("/tmp/userspace-link");
    unlink("/tmp/us-dir/inner");
    rmdir("/tmp/us-dir");
    printf("MUSL-USERSPACE-OK\n");
    return 46;
}
