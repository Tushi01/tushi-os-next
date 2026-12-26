/* mkimage — build a TushiFS disk image on the host (M5).
 *
 * Usage:
 *   mkimage [--size <bytes|NK|NM>] [--no-compat] <image> [src:dst ...]
 *   mkimage --list <image>
 *
 * Create mode truncates/creates <image> (default 16 MiB), formats
 * it as TushiFS, creates the FHS skeleton (/bin /usr/bin
 * /usr/lib /lib /etc /tmp sticky /var /dev /proc /run/user
 * /home /root,
 * /etc/passwd+group+resolv.conf, mtab/sh/libc symlinks, M14),
 * writes /etc/motd and
 * /etc/shell-script, then copies each src:dst pair into the image
 * (dst is an absolute TushiFS path; parent directories are created
 * as needed). /etc/secret is deliberately NOT created here: the
 * kernel selftest creates it with mode 0600 for permtest.
 *
 * --no-compat is accepted for Makefile compatibility but is a
 * no-op: mkimage copies exactly the pairs it is given, so choosing
 * whether Linux/Windows compat binaries go into the image is the
 * caller's (the Makefile's) decision, expressed by which pairs it
 * passes.
 *
 * Permissions: tushifs_create makes files 0644; executables (dst
 * under /bin/, or a src with any host execute bit) are raised to
 * 0755 with tushifs_chmod and verified by re-statting the file.
 * If that cannot be verified, a warning is printed and the file
 * keeps 0644 (the kernel selftest can chmod it instead).
 *
 * --list mounts an existing image read-only in practice (nothing
 * is written) and prints "perms type size path" for every entry.
 * --cat <image> <path> prints one file's contents to stdout.
 *
 * Build: gcc -I fs -I drivers tools/mkimage.c fs/tushifs.c -o mkimage
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include "tushifs.h"

/* Host realtime for TushiFS timestamp stamps: image files get
 * real build-time a/m/c instead of epoch. Only installed in
 * create mode -- --list/--cat must never stamp (relatime). */
static void host_clock(void *ctx, tushifs_time_t *out)
{
    struct timespec ts;
    (void)ctx;
    clock_gettime(CLOCK_REALTIME, &ts);
    out->sec = (int64_t)ts.tv_sec;
    out->nsec = (uint32_t)ts.tv_nsec;
}

#define DEFAULT_SIZE (16ull * 1024 * 1024)

static const char MOTD[] = "Benvenuto su Tushi OS NEXT\n";
static const char NOTE[] =
    "Appunti di Tushi\n"
    "\n"
    "Benvenuto in Tushi Text.\n"
    "Scrivi qui e salva con Ctrl+S.\n";
static const char README_HOME[] =
    "Tushi OS NEXT - cartella home\n"
    "Explorer naviga il vero TushiFS.\n"
    "Text salva su disco, Terminal esegue comandi veri.\n";
static const char DESKTOP_CONF[] = "theme=dark\n";
static const char SHELL_SCRIPT[] =
    "help\n"
    "ls /bin\n"
    "cat /etc/motd\n"
    "echo shell-echo-ok\n"
    "run /bin/hello world\n"
    "exit\n";

/* ---- file-backed block device (512-byte sectors) ---- */

typedef struct {
    FILE *f;
    uint64_t sectors;
} filedev_t;

static int file_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    filedev_t *d = ctx;
    if (lba + count > d->sectors)
        return BLOCK_ERR_RANGE;
    if (fseek(d->f, (long)(lba * 512u), SEEK_SET) != 0)
        return BLOCK_ERR_IO;
    if (count && fread(buf, 512, count, d->f) != count)
        return BLOCK_ERR_IO;
    return BLOCK_OK;
}

static int file_write(void *ctx, uint64_t lba, uint32_t count,
                      const void *buf)
{
    filedev_t *d = ctx;
    if (lba + count > d->sectors)
        return BLOCK_ERR_RANGE;
    if (fseek(d->f, (long)(lba * 512u), SEEK_SET) != 0)
        return BLOCK_ERR_IO;
    if (count && fwrite(buf, 512, count, d->f) != count)
        return BLOCK_ERR_IO;
    return BLOCK_OK;
}

static int file_flush(void *ctx)
{
    filedev_t *d = ctx;
    if (fflush(d->f) != 0)
        return BLOCK_ERR_IO;
    return fsync(fileno(d->f)) == 0 ? BLOCK_OK : BLOCK_ERR_IO;
}

/* ---- helpers ---- */

static void die(const char *what, int rc)
{
    fprintf(stderr, "mkimage: %s failed (rc=%d)\n", what, rc);
    exit(1);
}

/* Create every parent directory of dst (and dst itself when
 * is_dir). Existing components are fine. */
static void make_parents(tushifs_t *fs, const char *dst, int is_dir)
{
    char path[256];
    if (strlen(dst) >= sizeof(path))
        die("path too long", -1);
    strcpy(path, dst);
    for (char *p = path + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            int rc = tushifs_create(fs, path, 1);
            if (rc != 0 && rc != TUSHIFS_ERR_EXIST)
                die(path, rc);
            *p = '/';
        }
    }
    if (is_dir) {
        int rc = tushifs_create(fs, path, 1);
        if (rc != 0 && rc != TUSHIFS_ERR_EXIST)
            die(path, rc);
    }
}

static void write_file(tushifs_t *fs, const char *dst, const void *data,
                       uint64_t len)
{
    make_parents(fs, dst, 0);
    int rc = tushifs_create(fs, dst, 0);
    if (rc != 0)
        die(dst, rc);
    uint64_t off = 0;
    while (off < len) {
        uint64_t chunk = len - off;
        if (chunk > 65536)
            chunk = 65536;
        uint64_t wrote = 0;
        rc = tushifs_write(fs, dst, off, (const uint8_t *)data + off,
                           chunk, &wrote);
        if (rc != 0 || wrote != chunk)
            die(dst, rc);
        off += wrote;
    }
}

/* Raise a file to 0755 via the fs API. Returns 1 when verified
 * via stat, 0 otherwise. */
static int chmod_0755(tushifs_t *fs, const char *path)
{
    tushifs_stat_t st;
    if (tushifs_chmod(fs, path, 0755) != 0)
        return 0;
    return tushifs_stat(fs, path, &st) == 0 && st.perms == 0755;
}

static void copy_pair(tushifs_t *fs, const char *pair)
{
    const char *colon = strrchr(pair, ':');
    if (!colon || colon == pair || colon[1] != '/') {
        fprintf(stderr, "mkimage: bad pair '%s' (want src:/abs/dst)\n",
                pair);
        exit(1);
    }
    char src[512];
    if ((size_t)(colon - pair) >= sizeof(src))
        die("src path too long", -1);
    memcpy(src, pair, (size_t)(colon - pair));
    src[colon - pair] = '\0';
    const char *dst = colon + 1;

    FILE *in = fopen(src, "rb");
    if (!in) {
        perror(src);
        exit(1);
    }
    struct stat hst;
    int host_exec = stat(src, &hst) == 0 && (hst.st_mode & 0111) != 0;
    fseek(in, 0, SEEK_END);
    long size = ftell(in);
    fseek(in, 0, SEEK_SET);
    if (size < 0)
        die(src, -1);
    uint8_t *data = malloc(size ? (size_t)size : 1);
    if (!data)
        die("malloc", -1);
    if (size && fread(data, 1, (size_t)size, in) != (size_t)size)
        die(src, -1);
    fclose(in);

    write_file(fs, dst, data, (uint64_t)size);
    free(data);

    int executable = host_exec || strncmp(dst, "/bin/", 5) == 0 ||
                     strncmp(dst, "/usr/bin/", 9) == 0;
    const char *perms = "0644";
    if (executable) {
        if (chmod_0755(fs, dst)) {
            perms = "0755";
        } else {
            fprintf(stderr,
                    "mkimage: WARNING: could not set 0755 on %s; "
                    "kernel selftest must chmod it\n", dst);
        }
    }
    printf("  %s %s (%ld bytes)\n", perms, dst, size);
}

/* ---- --list ---- */

typedef struct {
    char names[256][64];
    int is_dir[256];
    int count;
} listing_t;

static int list_cb(void *ctx, const char *name, int is_dir, uint64_t size)
{
    (void)size;
    listing_t *l = ctx;
    if (l->count < 256) {
        snprintf(l->names[l->count], sizeof(l->names[0]), "%s", name);
        l->is_dir[l->count] = is_dir;
        l->count++;
    }
    return 0;
}

static void list_recursive(tushifs_t *fs, const char *path)
{
    static int depth;
    if (++depth > 32)
        die("directory cycle/depth", -1);
    listing_t *l = calloc(1, sizeof(*l));
    if (!l)
        die("malloc", -1);
    int rc = tushifs_list(fs, path, list_cb, l);
    if (rc != 0)
        die(path, rc);
    for (int i = 0; i < l->count; i++) {
        char child[512];
        snprintf(child, sizeof(child), "%s%s%s", path,
                 strcmp(path, "/") == 0 ? "" : "/", l->names[i]);
        tushifs_stat_t st;
        if (tushifs_stat(fs, child, &st) != 0)
            die(child, -1);
        printf("%04o %s %llu %s\n", st.perms,
               st.type == TUSHIFS_TYPE_DIR ? "dir "
               : st.type == TUSHIFS_TYPE_LINK ? "link"
                                              : "file",
               (unsigned long long)st.size, child);
        if (st.is_dir)
            list_recursive(fs, child);
    }
    depth--;
    free(l);
}

/* ---- main ---- */

static uint64_t parse_size(const char *s)
{
    char *end;
    uint64_t v = strtoull(s, &end, 0);
    if (end == s)
        die("bad --size", -1);
    if (v > (1ull << 40))
        die("bad --size", -1);
    if (*end == 'K' || *end == 'k')
        v *= 1024ull, end++;
    else if (*end == 'M' || *end == 'm')
        v *= 1024ull * 1024, end++;
    if (*end)
        die("bad --size", -1);
    return v;
}

int main(int argc, char **argv)
{
    uint64_t size = DEFAULT_SIZE;
    int list_only = 0;
    int cat_only = 0;
    int i = 1;
    for (; i < argc; i++) {
        if (strcmp(argv[i], "--size") == 0 && i + 1 < argc)
            size = parse_size(argv[++i]);
        else if (strcmp(argv[i], "--list") == 0)
            list_only = 1;
        else if (strcmp(argv[i], "--cat") == 0)
            cat_only = 1;
        else if (strcmp(argv[i], "--no-compat") == 0)
            ; /* no-op by design, see header comment */
        else
            break;
    }
    if (i >= argc) {
        fprintf(stderr,
                "usage: mkimage [--size N] [--no-compat] <image> "
                "[src:dst ...]\n       mkimage --list <image>\n"
                "       mkimage --cat <image> <path>\n");
        return 1;
    }
    const char *image = argv[i++];

    filedev_t fd = {NULL, 0};
    if (list_only || cat_only) {
        fd.f = fopen(image, "rb");
        if (!fd.f) {
            perror(image);
            return 1;
        }
        fseek(fd.f, 0, SEEK_END);
        fd.sectors = (uint64_t)ftell(fd.f) / 512u;
    } else {
        int raw = open(image, O_CREAT | O_TRUNC | O_RDWR, 0644);
        if (raw < 0 || ftruncate(raw, (off_t)size) != 0) {
            perror(image);
            return 1;
        }
        fd.f = fdopen(raw, "r+b");
        if (!fd.f) {
            perror(image);
            return 1;
        }
        fd.sectors = size / 512u;
    }
    blockdev_t dev = {&fd, fd.sectors, file_read, file_write, file_flush};

    static tushifs_t fs;
    int rc;
    if (!list_only && !cat_only) {
        rc = tushifs_format(&dev);
        if (rc != 0)
            die("tushifs_format", rc);
    }
    rc = tushifs_mount(&fs, &dev);
    if (rc != 0)
        die("tushifs_mount", rc);
    if (!list_only && !cat_only)
        tushifs_set_clock(&fs, host_clock, NULL);

    if (list_only) {
        list_recursive(&fs, "/");
        fclose(fd.f);
        return 0;
    }
    if (cat_only) {
        if (i >= argc) {
            fprintf(stderr, "mkimage: --cat needs a path\n");
            return 1;
        }
        uint8_t buf[4096];
        uint64_t off = 0;
        for (;;) {
            uint64_t got = 0;
            rc = tushifs_read(&fs, argv[i], off, buf, sizeof(buf), &got);
            if (rc != 0)
                die(argv[i], rc);
            if (got == 0)
                break;
            fwrite(buf, 1, (size_t)got, stdout);
            off += got;
        }
        fclose(fd.f);
        return 0;
    }

    /* FHS skeleton (M14): same layout the kernel seeds at
     * mount and the installer writes. /proc and /dev are
     * mount-point dirs shadowed by the VFS overlays. */
    make_parents(&fs, "/bin", 1);
    make_parents(&fs, "/usr/bin", 1);
    make_parents(&fs, "/usr/lib", 1);
    make_parents(&fs, "/lib", 1);
    make_parents(&fs, "/etc", 1);
    make_parents(&fs, "/tmp", 1);
    if (tushifs_chmod(&fs, "/tmp", 01777) != 0)
        die("chmod /tmp sticky", -1);
    make_parents(&fs, "/var/tmp", 1);
    if (tushifs_chmod(&fs, "/var/tmp", 01777) != 0)
        die("chmod /var/tmp sticky", -1);
    make_parents(&fs, "/dev", 1);
    make_parents(&fs, "/proc", 1);
    /* /run/user: parent of the per-user runtime dir; the
     * kernel creates /run/user/1000 (0700) for the Wayland
     * display socket, logind-style. */
    make_parents(&fs, "/run/user", 1);
    make_parents(&fs, "/root", 1);
    if (tushifs_chmod(&fs, "/root", 0700) != 0)
        die("chmod /root", -1);
    write_file(&fs, "/etc/passwd",
               "root:x:0:0:root:/root:/bin/sh\n"
               "tushi:x:1000:1000:tushi:/home:/bin/sh\n",
               strlen("root:x:0:0:root:/root:/bin/sh\n"
                      "tushi:x:1000:1000:tushi:/home:/bin/sh\n"));
    write_file(&fs, "/etc/group",
               "root:x:0:\ntushi:x:1000:\n",
               strlen("root:x:0:\ntushi:x:1000:\n"));
    /* NSS: only the files backend exists (libnss_files.so.2
     * in the image, SWARM2 track E); say so explicitly. */
    write_file(&fs, "/etc/nsswitch.conf",
               "passwd: files\n"
               "group: files\n"
               "shadow: files\n"
               "hosts: files\n",
               strlen("passwd: files\n"
                      "group: files\n"
                      "shadow: files\n"
                      "hosts: files\n"));
    write_file(&fs, "/etc/resolv.conf",
               "# Tushi OS NEXT: QEMU slirp/peer default; the DHCP "
               "lease rewrites this file (M17)\n"
               "nameserver 10.0.2.3\n",
               strlen("# Tushi OS NEXT: QEMU slirp/peer default; "
                      "the DHCP lease rewrites this file (M17)\n"
                      "nameserver 10.0.2.3\n"));
    if (tushifs_symlink(&fs, "/etc/mtab", "/proc/mounts", 0,
                        0) != 0 ||
        tushifs_symlink(&fs, "/usr/bin/sh", "../../bin/sh", 0,
                        0) != 0 ||
        tushifs_symlink(&fs, "/usr/lib/libc.so",
                        "../../lib/libc.so", 0, 0) != 0)
        die("FHS symlinks", -1);
    write_file(&fs, "/etc/motd", MOTD, strlen(MOTD));
    write_file(&fs, "/home/note.txt", NOTE, strlen(NOTE));
    write_file(&fs, "/home/readme.txt", README_HOME,
               strlen(README_HOME));
    write_file(&fs, "/home/desktop.conf", DESKTOP_CONF,
               strlen(DESKTOP_CONF));
    /* /home belongs to utente tushi (uid/gid 1000, M11): the
     * desktop/shell/apps run unprivileged and write only there.
     * System dirs/files stay root-owned 0755/0644. */
    if (tushifs_chown(&fs, "/home", 1000, 1000) != 0 ||
        tushifs_chown(&fs, "/home/note.txt", 1000, 1000) != 0 ||
        tushifs_chown(&fs, "/home/readme.txt", 1000, 1000) != 0 ||
        tushifs_chown(&fs, "/home/desktop.conf", 1000, 1000) != 0)
        die("chown /home", -1);
    /* /update (when present) is user-owned so uid 1000 can
     * deposit a signed package; the signature authenticates it. */
    {
        tushifs_stat_t st;
        if (tushifs_stat(&fs, "/update", &st) == 0 &&
            tushifs_chown(&fs, "/update", 1000, 1000) != 0)
            die("chown /update", -1);
    }
    write_file(&fs, "/etc/shell-script", SHELL_SCRIPT,
               strlen(SHELL_SCRIPT));
    /* Self-test gate (M11 F4): only disks built by mkimage
     * (live/test) carry /etc/selftest; the installer does NOT
     * copy it, so an installed system never runs the M3-M6/M9
     * kernel self-tests at boot. */
    write_file(&fs, "/etc/selftest", "1\n", 2);
    printf("mkimage: %s (%llu MiB), base dirs + /etc/motd + "
           "/etc/shell-script\n",
           image, (unsigned long long)(size / (1024 * 1024)));
    for (; i < argc; i++)
        copy_pair(&fs, argv[i]);
    if (file_flush(&fd) != 0)
        die("flush", -1);
    fclose(fd.f);
    printf("mkimage: done, %llu/%llu blocks free\n",
           (unsigned long long)tushifs_free_blocks(&fs),
           (unsigned long long)tushifs_total_blocks(&fs));
    return 0;
}
