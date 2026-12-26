/* VFS layer (M4): PCI scan -> VirtIO block -> TushiFS mount, plus
 * the per-process fd table behind the file syscalls. One root
 * mount, one fs mutex (TushiFS is not thread-safe), open-file table
 * shared with per-task fd slots referencing it.
 *
 * M14 userspace: symlink resolution (component-wise, ELOOP at
 * 40), virtual /proc (procfs.c) and /dev (devfs.h) overlays
 * shadowing the real mount-point directories, sticky-bit
 * enforcement, and FHS seeding at mount. Virtual entries are
 * read-only as a namespace (create/unlink/rename/chmod/chown
 * = EROFS); device/proc file semantics are real per kind. */
#include <stddef.h>
#include "vfs.h"
#include "kernel.h"
#include "process.h"
#include "log.h"
#include "pci.h"
#include "virtio_blk.h"
#include "ahci.h"
#include "nvme.h"
#include "tushifs.h"
#include "gpt.h"
#include "tushi/syscall.h"
#include "cred.h"
#include "path_resolve.h"
#include "procfs.h"
#include "devfs.h"
#include "serial.h"
#include "pit.h"
#include "display.h" /* sys_time_kernel: RTC for realtime anchor */
#include "hal.h"
#include "compat.h" /* signal_deliverable + tty_read_gate (M16) */

#define OPEN_MAX 32
#define PATH_MAX 128

enum of_kind { OF_REG = 0, OF_DEV, OF_PROC };
#define OF_VDATA_MAX 2048
typedef struct {
    int used;
    char path[PATH_MAX]; /* resolved path (symlinks followed) */
    uint64_t offset;
    int is_dir;
    int can_read;  /* access mode fixed at open (M5) */
    int can_write;
    uint32_t inode; /* identity check: path must still name it */
    uint32_t generation;
    int refs;       /* fd slots referencing this open file (M11) */
    int append;     /* O_APPEND: write seeks to end first */
    int kind;       /* enum of_kind (M14) */
    int dev_id;     /* enum devfs_id when OF_DEV */
    int nonblock;   /* O_NONBLOCK for /dev/tty reads */
    tushi_stat_t vst; /* stat snapshot for virtual kinds */
    uint32_t vlen;  /* proc content snapshot length */
    char vdata[OF_VDATA_MAX]; /* proc snapshot at open (M14) */
} open_file_t;

#define VFS_DISK_MAX 6
static virtio_blk_t g_disks[VFS_DISK_MAX];
static blockdev_t g_ahci_devs[4];
static blockdev_t g_nvme_dev;
static blockdev_t *g_disk_devs[VFS_DISK_MAX];
static int g_disk_ro[VFS_DISK_MAX];
static int g_disk_count;
static int g_root_disk = -1;
static uint64_t g_root_part_lba; /* 0 = whole-disk root (pre-M10) */
static uint64_t g_root_esp_lba;  /* ESP partition on root disk, 0 none */
static uint64_t g_root_esp_sectors;

/* Offset blockdev for a GPT partition root. */
typedef struct {
    blockdev_t *inner;
    uint64_t off;
    uint64_t count;
} part_ctx_t;
static part_ctx_t g_part_ctx;
static blockdev_t g_part_dev;
static int part_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    part_ctx_t *p = ctx;
    if (lba > p->count || (uint64_t)count > p->count - lba)
        return BLOCK_ERR_RANGE;
    return p->inner->read(p->inner->ctx, p->off + lba, count, buf);
}
static int part_write(void *ctx, uint64_t lba, uint32_t count,
                      const void *buf)
{
    part_ctx_t *p = ctx;
    if (lba > p->count || (uint64_t)count > p->count - lba)
        return BLOCK_ERR_RANGE;
    return p->inner->write(p->inner->ctx, p->off + lba, count, buf);
}
static int part_flush(void *ctx)
{
    part_ctx_t *p = ctx;
    return p->inner->flush ? p->inner->flush(p->inner->ctx) : 0;
}

int vfs_disk_count(void) { return g_disk_count; }
blockdev_t *vfs_disk(int idx)
{
    return (idx >= 0 && idx < g_disk_count) ? g_disk_devs[idx] : NULL;
}
int vfs_root_disk_index(void) { return g_root_disk; }
uint64_t vfs_root_esp_lba(void) { return g_root_esp_lba; }
uint64_t vfs_root_esp_sectors(void) { return g_root_esp_sectors; }
uint64_t vfs_root_part_lba(void) { return g_root_part_lba; }

static tushifs_t g_fs;
static mutex_t g_fs_mutex;
static int g_mounted;
static int g_read_only;
static open_file_t g_open[OPEN_MAX];

static int map_err(int rc);

/* ---- anchored realtime (shared by CLOCK_REALTIME and the
 * TushiFS timestamp stamps, so a file written "now" never
 * compares older than a target built a tick earlier) ----
 * The old reading, RTC whole seconds plus (pit % 100) as the
 * fraction, could step backwards by up to a second whenever
 * the PIT second wrapped before the RTC second ticked: GNU
 * make would then miss a rebuild. Anchoring the RTC reading
 * to the PIT tick at first use makes realtime monotonic
 * non-decreasing at the honest 10 ms PIT grain. Declared:
 * no re-anchor, so it may drift from the RTC over long
 * uptime (no clock_settime exists to adjust either). */
static int64_t g_rt_base_sec;
static uint64_t g_rt_base_ticks;
static int g_rt_anchored;

void vfs_realtime_now(int64_t *sec, uint32_t *nsec)
{
    uint64_t ticks = pit_ticks();
    if (!g_rt_anchored) {
        tushi_time_t tm;
        sys_time_kernel(&tm);
        /* days-from-civil (Howard Hinnant's algorithm) */
        int64_t y = (int64_t)tm.year - (tm.month <= 2);
        uint64_t era = (uint64_t)(y >= 0 ? y : y - 399) / 400;
        uint64_t yoe = (uint64_t)y - era * 400;
        uint64_t mp = ((uint64_t)tm.month + 9) % 12;
        uint64_t doy = (153 * mp + 2) / 5 + tm.day - 1;
        uint64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
        int64_t days = (int64_t)(era * 146097 + doe) - 719468;
        g_rt_base_sec = days * 86400 + (int64_t)tm.hour * 3600 +
                        (int64_t)tm.minute * 60 + tm.second;
        g_rt_base_ticks = ticks;
        g_rt_anchored = 1;
    }
    uint64_t elapsed = ticks - g_rt_base_ticks; /* 100 Hz PIT */
    *sec = g_rt_base_sec + (int64_t)(elapsed / 100);
    *nsec = (uint32_t)(elapsed % 100) * 10000000u;
}

/* TushiFS clock callback: same anchored realtime. */
static void vfs_fs_clock(void *ctx, tushifs_time_t *out)
{
    (void)ctx;
    vfs_realtime_now(&out->sec, &out->nsec);
}

/* Permission bits via cred.h: root bypasses; owner/group/other
 * bits against the inode owner uid/gid (M11). */
static cred_t task_cred(task_t *t)
{
    cred_t c = {t->uid, t->gid, t->caps};
    return c;
}

int vfs_exec_allowed(int uid, int gid, uint32_t perms,
                     uint32_t owner_uid, uint32_t owner_gid)
{
    cred_t c = {uid, gid, 0};
    return cred_perm_ok(&c, perms, owner_uid, owner_gid, 1);
}


/* ---- M14: virtual /proc + /dev overlay, symlink resolution ----
 * Caller holds g_fs_mutex for everything in this section. */

static int is_virtual(const char *path)
{
    return (path[0] == '/' &&
            ((path[1] == 'p' && path[2] == 'r' && path[3] == 'o' &&
              path[4] == 'c' && (path[5] == '/' || !path[5])) ||
             (path[1] == 'd' && path[2] == 'e' && path[3] == 'v' &&
              (path[4] == '/' || !path[4]))));
}
static int is_proc_path(const char *path)
{
    return path[1] == 'p' && path[2] == 'r' && path[3] == 'o' &&
           path[4] == 'c' && (path[5] == '/' || !path[5]);
}

/* Virtual entries have no stored times: report the current
 * realtime for all three, like procfs/devtmpfs roughly do. */
static void stat_times_now(tushi_stat_t *out)
{
    int64_t sec;
    uint32_t nsec;
    vfs_realtime_now(&sec, &nsec);
    out->atime_sec = out->mtime_sec = out->ctime_sec = sec;
    out->atime_nsec = out->mtime_nsec = out->ctime_nsec = nsec;
}

/* lstat semantics: final symlink NOT followed (/proc/self is
 * a link here). gen_out (regular files only) may be NULL. */
static int stat_locked(task_t *t, const char *path,
                       tushi_stat_t *out, uint32_t *gen_out)
{
    if (gen_out)
        *gen_out = 0;
    if (is_virtual(path)) {
        memset(out, 0, sizeof(*out));
        stat_times_now(out);
        if (is_proc_path(path)) {
            procfs_ref_t ref;
            int rc = procfs_parse(t, path, &ref);
            if (rc != 0)
                return rc;
            procfs_stat(t, &ref, out); /* memsets out first */
            stat_times_now(out);
            return 0;
        }
        /* /dev */
        if (path[4] == '\0') {
            out->inode = 0x60000000u;
            out->is_dir = 1;
            out->type = TUSHI_TYPE_DIR;
            out->perms = 0555;
            return 0;
        }
        const char *name = path + 5;
        int len = 0;
        while (name[len] && name[len] != '/')
            len++;
        int id = devfs_lookup(name, len);
        if (id < 0)
            return -TUSHI_ENOENT;
        if (name[len] == '/')
            return -TUSHI_ENOTDIR;
        out->inode = 0x60000000u + 1u + (uint32_t)id;
        out->type = TUSHI_TYPE_CHAR;
        out->perms = devfs_table[id].perms;
        out->rdev = (devfs_table[id].major << 8) |
                    devfs_table[id].minor;
        return 0;
    }
    if (!g_mounted)
        return -TUSHI_ENOENT;
    tushifs_stat_t st;
    int rc = tushifs_stat(&g_fs, path, &st);
    if (rc != 0)
        return map_err(rc);
    memset(out, 0, sizeof(*out));
    out->size = st.size;
    out->inode = st.inode;
    out->is_dir = st.is_dir;
    out->perms = st.perms;
    out->owner_uid = st.owner_uid;
    out->owner_gid = st.owner_gid;
    out->type = st.type;
    out->atime_sec = st.atime.sec;
    out->atime_nsec = st.atime.nsec;
    out->mtime_sec = st.mtime.sec;
    out->mtime_nsec = st.mtime.nsec;
    out->ctime_sec = st.ctime.sec;
    out->ctime_nsec = st.ctime.nsec;
    if (gen_out)
        *gen_out = st.generation;
    return 0;
}

static int perm_ok_stat(task_t *t, const tushi_stat_t *st,
                        uint32_t need)
{
    cred_t c = task_cred(t);
    return cred_perm_ok(&c, st->perms, st->owner_uid,
                        st->owner_gid, need);
}

static void str_copy(char *dst, const char *src, int cap)
{
    int i = 0;
    while (src[i] && i < cap - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}
static int str_len128(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

/* Resolve symlinks component-wise (M14). follow_final=0 leaves
 * the final component as-is (lstat/unlink/rename/symlink).
 * Intermediate directories are execute-checked as traversed,
 * including the target's ancestors after each splice; the
 * final component's permission is the caller's check. A
 * missing component stops resolution and returns the path so
 * far spliced: the caller produces ENOENT/creates the target
 * (dangling symlink + O_CREAT) exactly like Linux. More than
 * 40 links is ELOOP. */
static int resolve_links(task_t *t, const char *path,
                         int follow_final, char *out)
{
    char cur[PATH_MAX];
    str_copy(cur, path, PATH_MAX);
    for (int iter = 0; iter <= 40; iter++) {
        /* "/" itself must be searchable (review: chmod 0700 /) */
        if (cur[1] != '\0' && t->uid != 0 && g_mounted) {
            tushi_stat_t rst;
            int rc = stat_locked(t, "/", &rst, NULL);
            if (rc != 0)
                return rc;
            if (!perm_ok_stat(t, &rst, 1))
                return -TUSHI_EACCES;
        }
        int spliced = 0;
        int len = str_len128(cur);
        for (int i = 1; i <= len; i++) {
            if (cur[i] != '/' && cur[i] != '\0')
                continue;
            int is_final = cur[i] == '\0';
            if (is_final && !follow_final)
                break;
            char prefix[PATH_MAX];
            for (int j = 0; j < i; j++)
                prefix[j] = cur[j];
            prefix[i] = '\0';
            tushi_stat_t st;
            int rc = stat_locked(t, prefix, &st, NULL);
            if (rc == -TUSHI_ENOENT)
                goto done; /* dangling/missing: caller decides */
            if (rc != 0)
                return rc;
            if (st.type == TUSHI_TYPE_LINK) {
                char target[PATH_MAX];
                if (str_len128(prefix) == 10 &&
                    prefix[1] == 'p' && prefix[5] == '/' &&
                    prefix[6] == 's' && prefix[7] == 'e' &&
                    prefix[8] == 'l' && prefix[9] == 'f') {
                    /* /proc/self -> "<pid>" */
                    int pid = t->tgid, n = 0;
                    char rev[12];
                    if (pid == 0)
                        rev[n++] = '0';
                    while (pid > 0) {
                        rev[n++] = (char)('0' + pid % 10);
                        pid /= 10;
                    }
                    int k = 0;
                    while (n)
                        target[k++] = rev[--n];
                    target[k] = '\0';
                } else {
                    uint64_t tl = 0;
                    int trc = tushifs_readlink(&g_fs, prefix,
                                               target,
                                               sizeof(target),
                                               &tl);
                    if (trc != 0)
                        return map_err(trc);
                    target[tl < sizeof(target) ? tl
                                               : sizeof(target) - 1]
                        = '\0';
                }
                char joined[PATH_MAX * 2];
                int jn = 0;
                if (target[0] != '/') {
                    /* relative to the link's parent directory */
                    int last = 0;
                    for (int j = 0; prefix[j]; j++)
                        if (prefix[j] == '/')
                            last = j;
                    for (int j = 0; j < last; j++)
                        joined[jn++] = prefix[j];
                    joined[jn++] = '/';
                }
                for (int j = 0; target[j] &&
                                jn < (int)sizeof(joined) - 1; j++)
                    joined[jn++] = target[j];
                for (int j = i; cur[j] &&
                                jn < (int)sizeof(joined) - 1; j++)
                    joined[jn++] = cur[j];
                joined[jn] = '\0';
                char norm[PATH_MAX];
                if (tushi_path_resolve("/", joined, norm,
                                       PATH_MAX) != 0)
                    return -TUSHI_EINVAL; /* resolved too long */
                str_copy(cur, norm, PATH_MAX);
                spliced = 1;
                break;
            }
            if (!is_final) {
                if (!st.is_dir)
                    return -TUSHI_ENOTDIR;
                if (!perm_ok_stat(t, &st, 1))
                    return -TUSHI_EACCES;
            }
        }
        if (!spliced)
            goto done;
        if (iter == 40)
            return -TUSHI_ELOOP;
    }
done:
    str_copy(out, cur, PATH_MAX);
    return 0;
}

/* Sticky-bit rule (M14): in a sticky directory only the file
 * owner, the directory owner or root may unlink/rename an
 * entry. path is resolved (parent components followed). */
static int sticky_ok(task_t *t, const char *path)
{
    if (t->uid == 0)
        return 0;
    char parent[PATH_MAX];
    int last = -1;
    for (int i = 0; path[i]; i++)
        if (path[i] == '/')
            last = i;
    if (last <= 0)
        return 0; /* parent is "/" (not sticky by seeding) */
    for (int i = 0; i < last; i++)
        parent[i] = path[i];
    parent[last] = '\0';
    tushi_stat_t pst, st;
    if (stat_locked(t, parent, &pst, NULL) != 0)
        return 0; /* caller reports the real error */
    if (!(pst.perms & 01000u))
        return 0;
    if ((uint32_t)t->uid == pst.owner_uid)
        return 0;
    if (stat_locked(t, path, &st, NULL) != 0)
        return 0; /* missing dst: nothing to protect */
    return (uint32_t)t->uid == st.owner_uid ? 0 : -TUSHI_EPERM;
}

/* Caller holds g_fs_mutex. Every ancestor directory of path must
 * grant execute (review finding 5). Root bypasses. */
static int ancestors_ok(task_t *t, const char *path)
{
    if (t->uid == 0)
        return 0;
    /* Review: "/" itself is an ancestor of every absolute path;
     * chmod 0700 / must actually close the tree. */
    if (path[0] == '/' && path[1] != '\0' && g_mounted) {
        tushi_stat_t rst;
        if (stat_locked(t, "/", &rst, NULL) != 0)
            return -TUSHI_ENOENT;
        if (!perm_ok_stat(t, &rst, 1))
            return -TUSHI_EACCES;
    }
    char prefix[PATH_MAX];
    for (int i = 1; path[i]; i++) {
        if (path[i] != '/')
            continue;
        for (int j = 0; j < i; j++)
            prefix[j] = path[j];
        prefix[i] = '\0';
        tushi_stat_t st;
        int rc = stat_locked(t, prefix, &st, NULL);
        if (rc != 0)
            return rc;
        if (!st.is_dir)
            return -TUSHI_ENOTDIR;
        if (!perm_ok_stat(t, &st, 1))
            return -TUSHI_EACCES;
    }
    return 0;
}

int vfs_ancestors_ok_kernel(const char *path, int uid, int gid)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    task_t fake;
    memset(&fake, 0, sizeof(fake));
    fake.id = 1;
    fake.uid = uid;
    fake.gid = gid;
    mutex_lock(&g_fs_mutex);
    char resolved[PATH_MAX];
    int rc = resolve_links(&fake, path, 1, resolved);
    if (rc == 0)
        rc = ancestors_ok(&fake, resolved);
    mutex_unlock(&g_fs_mutex);
    return rc;
}

/* Parent directory path of `path` into dst ("/a/b" -> "/a",
 * "/a" -> "/"). Returns 0 ok. */
static int parent_path(const char *path, char *dst)
{
    int last = -1;
    for (int i = 0; path[i]; i++)
        if (path[i] == '/')
            last = i;
    if (last < 0)
        return -1;
    if (last == 0) {
        dst[0] = '/';
        dst[1] = '\0';
        return 0;
    }
    for (int i = 0; i < last; i++)
        dst[i] = path[i];
    dst[last] = '\0';
    return 0;
}

/* Caller holds g_fs_mutex. Check write+execute on the parent dir
 * of path (needed to create/unlink entries). */
static int parent_write_ok(task_t *t, const char *path)
{
    char parent[PATH_MAX];
    if (parent_path(path, parent) != 0)
        return -TUSHI_EINVAL;
    if (is_virtual(parent) || is_virtual(path))
        return -TUSHI_EROFS; /* /proc + /dev namespace is ro */
    tushi_stat_t st;
    int rc = stat_locked(t, parent, &st, NULL);
    if (rc != 0)
        return rc;
    if (!st.is_dir)
        return -TUSHI_ENOTDIR;
    if (ancestors_ok(t, path) != 0)
        return -TUSHI_EACCES;
    return perm_ok_stat(t, &st, 3) ? 0 : -TUSHI_EACCES;
}


static uint64_t alloc_contig_cb(uint32_t n, void *ctx)
{
    (void)ctx;
    return frames_alloc_contiguous(n);
}
static void *p2v_cb(uint64_t pa, void *ctx)
{
    (void)ctx;
    return phys_ptr(pa);
}

int vfs_mounted(void) { return g_mounted; }
int vfs_read_only(void) { return g_read_only; }

void vfs_fd_ref(int idx)
{
    if (idx < 0 || idx >= OPEN_MAX)
        return;
    mutex_lock(&g_fs_mutex);
    if (g_open[idx].used)
        g_open[idx].refs++;
    mutex_unlock(&g_fs_mutex);
}

void vfs_fd_unref(int idx)
{
    if (idx < 0 || idx >= OPEN_MAX)
        return;
    mutex_lock(&g_fs_mutex);
    if (g_open[idx].used && --g_open[idx].refs <= 0) {
        g_open[idx].used = 0;
        g_open[idx].refs = 0;
    }
    mutex_unlock(&g_fs_mutex);
}
tushifs_t *vfs_root_fs(void) { return g_mounted ? &g_fs : NULL; }
void vfs_lock(void) { mutex_lock(&g_fs_mutex); }
void vfs_unlock(void) { mutex_unlock(&g_fs_mutex); }


/* ---- FHS seeding (M14) ----
 * At mount, on a writable root, make sure the FHS skeleton
 * exists so old images and blank disks gain it without a
 * reinstall: directories, /etc/passwd+group+resolv.conf
 * (only when missing, never overwritten), /tmp sticky, and
 * the classic symlinks when their targets exist. /proc and
 * /dev are real mount-point dirs shadowed by the overlays.
 * mkimage and the installer create the same layout at build/
 * install time; this is the upgrade path. */
static int seed_dir(const char *path, uint16_t perms)
{
    tushifs_stat_t st;
    if (tushifs_stat(&g_fs, path, &st) == 0)
        return 0;
    if (tushifs_create(&g_fs, path, 1) != 0)
        return 0;
    if (perms != 0755)
        (void)tushifs_chmod(&g_fs, path, perms);
    return 1;
}
static void seed_file(const char *path, const char *content)
{
    tushifs_stat_t st;
    if (tushifs_stat(&g_fs, path, &st) == 0)
        return;
    if (tushifs_create(&g_fs, path, 0) != 0)
        return;
    uint64_t wrote = 0;
    (void)tushifs_write(&g_fs, path, 0, content,
                        (uint64_t)str_len128(content), &wrote);
}
static void seed_link(const char *path, const char *target,
                      const char *target_must_exist)
{
    tushifs_stat_t st;
    if (tushifs_stat(&g_fs, path, &st) == 0)
        return;
    if (target_must_exist &&
        tushifs_stat(&g_fs, target_must_exist, &st) != 0)
        return;
    (void)tushifs_symlink(&g_fs, path, target, 0, 0);
}
static void seed_fhs(void)
{
    if (g_read_only)
        return;
    static const char *const dirs[] = {
        "/bin", "/usr", "/usr/bin", "/usr/lib", "/lib", "/etc",
        "/var", "/dev", "/proc", "/run", "/run/user"
    };
    for (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++)
        seed_dir(dirs[i], 0755);
    seed_dir("/tmp", 01777);
    seed_dir("/var/tmp", 01777);
    seed_dir("/root", 0700);
    if (seed_dir("/home", 0755))
        (void)tushifs_chown(&g_fs, "/home", 1000, 1000);
    /* Honest accounts: root + the uid-1000 user the desktop/
     * shell run as (M11). No password hashes exist (no login
     * program), so the field is "x" with no shadow file. */
    seed_file("/etc/passwd",
              "root:x:0:0:root:/root:/bin/sh\n"
              "tushi:x:1000:1000:tushi:/home:/bin/sh\n");
    seed_file("/etc/group",
              "root:x:0:\n"
              "tushi:x:1000:\n");
    /* glibc NSS: files only (no nss modules shipped). */
    seed_file("/etc/nsswitch.conf",
              "passwd: files\n"
              "group: files\n"
              "shadow: files\n"
              "hosts: files\n");
    /* Default nameserver is the QEMU slirp/peer address; every
     * DHCP lease rewrites this file with the lease's DNS
     * server (net_lease_hook in kernel/ipc_sock.c, M17). */
    seed_file("/etc/resolv.conf",
              "# Tushi OS NEXT: QEMU slirp/peer default; the DHCP "
              "lease rewrites this file (M17)\n"
              "nameserver 10.0.2.3\n");
    seed_link("/etc/mtab", "/proc/mounts", NULL);
    seed_link("/usr/bin/sh", "../../bin/sh", "/bin/sh");
    seed_link("/usr/lib/libc.so", "../../lib/libc.so",
              "/lib/libc.so");
    klog(LOG_INFO, "vfs", "FHS skeleton ensured (M14)");
}

/* Returns 0 mounted, 1 no disk, 2 corrupt filesystem refused,
 * negative on driver error. */
int vfs_init(void)
{
    mutex_init(&g_fs_mutex);
    static pci_device_t devs[32];
    int n = pci_scan(devs, 32);
    if (n < 0)
        return -TUSHI_EIO;
    if (n == 32)
        klog(LOG_WARN, "pci", "scan truncated at 32 devices");
    klog(LOG_INFO, "pci", "%u devices found", (uint64_t)n);
    for (int i = 0; i < n; i++)
        klog(LOG_INFO, "pci",
             "%x:%x.%u vendor=%x device=%x class=%x/%x irq=%u",
             (uint64_t)devs[i].bus, (uint64_t)devs[i].dev,
             (uint64_t)devs[i].fn, (uint64_t)devs[i].vendor,
             (uint64_t)devs[i].device, (uint64_t)devs[i].class_code,
             (uint64_t)devs[i].subclass, (uint64_t)devs[i].irq_line);

    /* M9/M10: register every virtio-blk disk (installer target is
     * typically the second). Root selection: first disk with a
     * mountable TushiFS, either in a GPT TushiFS partition
     * (installed system) or whole-disk (pre-M10 live disk). Only if
     * nothing mounts and a whole disk is blank do we format it
     * (legacy behaviour); a corrupt FS is refused, never formatted
     * over. */
    g_disk_count = 0;
    for (int i = 0; i < n && g_disk_count < VFS_DISK_MAX; i++) {
        if (devs[i].vendor != VIRTIO_PCI_VENDOR_ID ||
            devs[i].device != VIRTIO_BLK_DEVICE_ID)
            continue;
        virtio_blk_t *vb = &g_disks[g_disk_count];
        int rc = virtio_blk_init(vb, &devs[i], alloc_contig_cb,
                                 p2v_cb, NULL);
        if (rc != 0) {
            klog(LOG_ERROR, "vfs", "virtio-blk init failed rc=%d",
                 (int64_t)rc);
            continue;
        }
        klog(LOG_INFO, "vfs",
             "disk%u virtio-blk capacity=%u sectors flush=%u ro=%u",
             (uint64_t)g_disk_count, vb->capacity,
             (uint64_t)vb->has_flush, (uint64_t)vb->read_only);
        g_disk_devs[g_disk_count] = &vb->dev;
        g_disk_ro[g_disk_count] = vb->read_only;
        g_disk_count++;
    }
    int virtio_count = g_disk_count;
    /* AHCI disks join the same registry (review M9/M10): installer
     * can target SATA and root can mount from an AHCI GPT disk.
     * Blank-format below stays virtio-only: an AHCI disk is never
     * auto-formatted. Root-from-AHCI is code-supported but NOT
     * TESTED in the boot suite (declared in docs/HARDWARE.md). */
    for (int nth = 0; nth < 4 && g_disk_count < VFS_DISK_MAX; nth++) {
        if (ahci_init_candidate(nth, &g_ahci_devs[nth]) != 0)
            break;
        g_disk_devs[g_disk_count] = &g_ahci_devs[nth];
        g_disk_ro[g_disk_count] = 0;
        klog(LOG_INFO, "vfs", "disk%u ahci model=%s capacity=%u sectors",
             (uint64_t)g_disk_count, ahci_model_nth(nth),
             ahci_sectors_nth(nth));
        g_disk_count++;
    }
    /* NVMe joins the registry too (M11 fase 4): installer target
     * and GPT root work through the same path; blank auto-format
     * stays virtio-only. */
    if (g_disk_count < VFS_DISK_MAX &&
        nvme_init(&g_nvme_dev) == 0) {
        g_disk_devs[g_disk_count] = &g_nvme_dev;
        g_disk_ro[g_disk_count] = 0;
        klog(LOG_INFO, "vfs", "disk%u nvme model=%s capacity=%u sectors",
             (uint64_t)g_disk_count, nvme_model(), nvme_sectors());
        g_disk_count++;
    }
    if (g_disk_count == 0) {
        klog(LOG_WARN, "vfs", "no block disk found");
        return 1;
    }

    int saw_corrupt = 0, blank_disk = -1;
    for (int d = 0; d < g_disk_count && !g_mounted; d++) {
        blockdev_t *dev = g_disk_devs[d];
        gpt_part_t parts[16];
        int np = gpt_parse(dev, parts, 16);
        if (np > 0) {
            gpt_part_t root, esp;
            if (gpt_find(parts, np, GPT_TYPE_TUSHIFS, &root) == 0) {
                g_part_ctx.inner = dev;
                g_part_ctx.off = root.first_lba;
                g_part_ctx.count = root.last_lba - root.first_lba + 1;
                g_part_dev.ctx = &g_part_ctx;
                g_part_dev.sector_count = g_part_ctx.count;
                g_part_dev.read = part_read;
                g_part_dev.write = part_write;
                g_part_dev.flush = part_flush;
                int rc = tushifs_mount(&g_fs, &g_part_dev);
                if (rc == 0) {
                    g_mounted = 1;
                    g_root_disk = d;
                    g_root_part_lba = root.first_lba;
                    g_read_only = g_disk_ro[d];
                    if (gpt_find(parts, np, GPT_TYPE_ESP, &esp) == 0) {
                        g_root_esp_lba = esp.first_lba;
                        g_root_esp_sectors =
                            esp.last_lba - esp.first_lba + 1;
                    }
                    klog(LOG_INFO, "vfs",
                         "root TushiFS on disk%u GPT partition lba=%u",
                         (uint64_t)d, root.first_lba);
                } else if (rc == TUSHIFS_ERR_CORRUPT) {
                    saw_corrupt = 1;
                }
                continue; /* GPT disk: never whole-disk format it */
            }
            continue; /* GPT without TushiFS root: not our root */
        }
        int rc = tushifs_mount(&g_fs, dev);
        if (rc == 0) {
            g_mounted = 1;
            g_root_disk = d;
            g_root_part_lba = 0;
            g_read_only = g_disk_ro[d];
        } else if (rc == TUSHIFS_ERR_BLANK) {
            if (blank_disk < 0 && d < virtio_count)
                blank_disk = d; /* never auto-format AHCI */
        } else if (rc == TUSHIFS_ERR_CORRUPT && d < virtio_count) {
            /* AHCI whole-disk non-TushiFS is typically the boot ESP:
             * not a corrupt root, just not our filesystem. */
            saw_corrupt = 1;
        }
    }
    if (!g_mounted && blank_disk >= 0 && !saw_corrupt) {
        klog(LOG_INFO, "vfs", "blank disk%u: formatting TushiFS",
             (uint64_t)blank_disk);
        int rc = tushifs_format(g_disk_devs[blank_disk]);
        if (rc != 0)
            return -TUSHI_EIO;
        rc = tushifs_mount(&g_fs, g_disk_devs[blank_disk]);
        if (rc != 0)
            return -TUSHI_EIO;
        g_mounted = 1;
        g_root_disk = blank_disk;
        g_read_only = g_disk_ro[blank_disk];
    }
    if (!g_mounted)
        return saw_corrupt ? 2 : 1; /* 1 = no root disk (M4 skip) */
    klog(LOG_INFO, "vfs", "TushiFS mounted: %u blocks, %u free",
         tushifs_total_blocks(&g_fs), tushifs_free_blocks(&g_fs));
    /* Real timestamps from the anchored realtime. A read-only
     * root gets no clock: stamps (relatime atime included)
     * must never write to it. */
    if (!g_read_only)
        tushifs_set_clock(&g_fs, vfs_fs_clock, NULL);
    seed_fhs();
    return 0;
}

static int map_err(int rc)
{
    switch (rc) {
    case 0: return 0;
    case TUSHIFS_ERR_NOENT: return -TUSHI_ENOENT;
    case TUSHIFS_ERR_EXIST: return -TUSHI_EEXIST;
    case TUSHIFS_ERR_NOSPC: return -TUSHI_ENOSPC;
    case TUSHIFS_ERR_NOTDIR: return -TUSHI_ENOTDIR;
    case TUSHIFS_ERR_ISDIR: return -TUSHI_EISDIR;
    case TUSHIFS_ERR_NOTEMPTY: return -TUSHI_ENOTEMPTY;
    case TUSHIFS_ERR_IO: return -TUSHI_EIO;
    case TUSHIFS_ERR_CORRUPT: return -TUSHI_EIO;
    default: return -TUSHI_EINVAL;
    }
}

/* Copy a NUL-terminated path from user, byte by byte so a string
 * ending at a page boundary never faults on the next page. */
static int copy_path(char *dst, uint64_t user_path)
{
    for (int i = 0; i < PATH_MAX; i++) {
        char c;
        if (copy_from_user(&c, user_path + (uint64_t)i, 1) != 0)
            return -TUSHI_EFAULT;
        dst[i] = c;
        if (c == '\0')
            return i == 0 ? -TUSHI_EINVAL : 0;
    }
    return -TUSHI_EINVAL; /* too long */
}

/* Copy a user path and resolve it against the task cwd (M12):
 * relative paths and "." / ".." become absolute normalized. */
int vfs_cwd_base(task_t *t, char *out, int cap); /* below */

static int resolve_user_path(task_t *t, uint64_t user_path, char *out)
{
    char raw[PATH_MAX];
    int rc = copy_path(raw, user_path);
    if (rc != 0)
        return rc;
    char base[PATH_MAX];
    if (raw[0] == '/') {
        base[0] = '/';
        base[1] = '\0';
    } else {
        rc = vfs_cwd_base(t, base, sizeof(base));
        if (rc != 0)
            return rc; /* cwd identity lost: honest ENOENT */
    }
    if (tushi_path_resolve(base, raw, out, PATH_MAX) != 0)
        return -TUSHI_EINVAL;
    return 0;
}

/* Caller holds g_fs_mutex and a reference on idx (fd_pin). */
static open_file_t *fd_lookup_idx(int idx)
{
    if (idx < 0 || idx >= OPEN_MAX || !g_open[idx].used)
        return NULL;
    return &g_open[idx];
}

int64_t vfs_open(task_t *t, uint64_t user_path, uint64_t flags)
{
    char path[PATH_MAX];
    int rc = resolve_user_path(t, user_path, path);
    if (rc != 0)
        return rc;
    return vfs_open_path(t, path, flags, -1, 0);
}

/* Kernel-path open (M12): path is absolute normalized. mode >= 0
 * is the creation mode, masked by the task umask; -1 keeps the
 * historical default perms. fd_flags are installed atomically
 * with the slot. The whole operation runs under the per-process
 * fd_mutex (review M13 H1): the slot search, the park on
 * g_fs_mutex (lock order fd_mutex -> g_fs_mutex) and the install
 * are one critical section, so two threads of a CLONE_FILES
 * process can never be handed the same slot, and no sibling
 * close/dup2 can tear the install. */
int64_t vfs_open_path(task_t *t, const char *path_in, uint64_t flags,
                      int mode, int fd_flags)
{
    if (!g_mounted && !is_virtual(path_in))
        return -TUSHI_ENOENT;
    char path[PATH_MAX];
    for (int i = 0; i < PATH_MAX; i++) {
        path[i] = path_in[i];
        if (!path[i])
            break;
        if (i == PATH_MAX - 1)
            return -TUSHI_EINVAL;
    }
    if (flags & ~(uint64_t)(TUSHI_OPEN_CREATE | TUSHI_OPEN_TRUNC |
                            TUSHI_OPEN_WRITE_ONLY | TUSHI_OPEN_READ_ONLY |
                            TUSHI_OPEN_APPEND | TUSHI_OPEN_NOFOLLOW))
        return -TUSHI_EINVAL;
    if ((flags & TUSHI_OPEN_WRITE_ONLY) && (flags & TUSHI_OPEN_READ_ONLY))
        return -TUSHI_EINVAL;
    int can_read = !(flags & TUSHI_OPEN_WRITE_ONLY);
    int can_write = !(flags & TUSHI_OPEN_READ_ONLY);
    if ((flags & TUSHI_OPEN_TRUNC) && !can_write)
        return -TUSHI_EINVAL;

    mutex_lock(t->fd_mutex);
    int slot = -1;
    int fd_limit = process_fd_limit(t);
    for (int i = 0; i < fd_limit; i++)
        if (t->fds[i] == FD_CLOSED) {
            slot = i;
            break;
        }
    if (slot < 0) {
        mutex_unlock(t->fd_mutex);
        return -TUSHI_EMFILE;
    }
    mutex_lock(&g_fs_mutex);
    int idx = -1;
    for (int i = 0; i < OPEN_MAX; i++)
        if (!g_open[i].used) {
            idx = i;
            g_open[i].used = 1; /* reserve before any mutation */
            g_open[i].refs = 1; /* the slot being installed */
            break;
        }
    int64_t result;
    if (idx < 0) {
        result = -TUSHI_ENOMEM;
        goto out;
    }
    g_open[idx].kind = OF_REG;
    g_open[idx].dev_id = -1;
    g_open[idx].vlen = 0;
    g_open[idx].nonblock = (fd_flags & 1) != 0; /* FD_FLAG_NONBLOCK */
    {
        /* Symlinks (M14): follow unless O_NOFOLLOW, which on a
         * final symlink is ELOOP (no O_PATH here). */
        char resolved[PATH_MAX];
        int rc = resolve_links(t, path,
                               !(flags & TUSHI_OPEN_NOFOLLOW),
                               resolved);
        if (rc != 0) {
            result = rc;
            goto fail;
        }
        str_copy(path, resolved, PATH_MAX);
        tushi_stat_t st;
        uint32_t gen = 0;
        rc = stat_locked(t, path, &st, &gen);
        if ((flags & TUSHI_OPEN_NOFOLLOW) && rc == 0 &&
            st.type == TUSHI_TYPE_LINK) {
            result = -TUSHI_ELOOP;
            goto fail;
        }
        if (is_virtual(path)) {
            if (rc != 0) {
                result = (flags & TUSHI_OPEN_CREATE)
                             ? -TUSHI_EROFS
                             : rc;
                goto fail;
            }
            uint32_t need = (can_read ? 4u : 0u) |
                            (can_write ? 2u : 0u);
            if (!st.is_dir && !perm_ok_stat(t, &st, need)) {
                result = -TUSHI_EACCES;
                goto fail;
            }
            if (st.is_dir && can_write &&
                (flags & TUSHI_OPEN_WRITE_ONLY)) {
                result = -TUSHI_EISDIR;
                goto fail;
            }
            /* O_TRUNC on a device is a no-op (Linux); on proc
             * the write-permission check above already failed
             * for non-root, root gets EINVAL at write time. */
            g_open[idx].kind = is_proc_path(path) ? OF_PROC
                                                  : OF_DEV;
            if (g_open[idx].kind == OF_DEV && !st.is_dir) {
                const char *name = path + 5;
                g_open[idx].dev_id =
                    devfs_lookup(name, str_len128(name));
            }
            if (g_open[idx].kind == OF_PROC && !st.is_dir) {
                procfs_ref_t ref;
                rc = procfs_parse(t, path, &ref);
                if (rc != 0) {
                    result = rc;
                    goto fail;
                }
                int n = procfs_content(t, &ref, g_read_only,
                                       g_open[idx].vdata,
                                       OF_VDATA_MAX);
                if (n < 0) {
                    result = n;
                    goto fail;
                }
                g_open[idx].vlen = (uint32_t)n;
                st.size = (uint64_t)n; /* snapshot is the truth */
            }
            g_open[idx].vst = st;
            g_open[idx].offset = 0;
            g_open[idx].is_dir = st.is_dir;
            g_open[idx].can_read = can_read;
            g_open[idx].can_write = can_write;
            g_open[idx].inode = (uint32_t)st.inode;
            g_open[idx].generation = 0;
            g_open[idx].append = (flags & TUSHI_OPEN_APPEND) != 0;
            str_copy(g_open[idx].path, path, PATH_MAX);
            t->fds[slot] = idx;
            t->fd_flags[slot] = fd_flags;
            result = slot;
            goto out;
        }
        if (!g_mounted) {
            result = -TUSHI_ENOENT;
            goto fail;
        }
        if (g_read_only && (flags & (TUSHI_OPEN_CREATE |
                                     TUSHI_OPEN_TRUNC))) {
            result = -TUSHI_EROFS;
            goto fail;
        }
        if (g_read_only && can_write &&
            (flags & TUSHI_OPEN_WRITE_ONLY)) {
            result = -TUSHI_EROFS;
            goto fail;
        }
        result = ancestors_ok(t, path);
        if (result != 0)
            goto fail;
        int just_created = 0;
        if (rc == -TUSHI_ENOENT && (flags & TUSHI_OPEN_CREATE)) {
            just_created = 1;
            int prc = parent_write_ok(t, path);
            if (prc != 0) {
                result = prc;
                goto fail;
            }
            int trc = tushifs_create_owner_gid(
                &g_fs, path, 0, (uint32_t)t->uid,
                (uint32_t)t->gid);
            if (trc == 0 && mode >= 0)
                trc = tushifs_chmod(
                    &g_fs, path,
                    (uint16_t)(mode & ~t->umask & 0777));
            if (trc != 0) {
                result = map_err(trc);
                goto fail;
            }
            rc = stat_locked(t, path, &st, &gen);
        }
        if (rc != 0) {
            result = rc;
            goto fail;
        }
        /* Linux: a just-created file is opened without the inode
         * permission check (mode 0 + O_CREAT|O_WRONLY succeeds). */
        if (!st.is_dir && !just_created) {
            uint32_t need = (can_read ? 4u : 0u) |
                            (can_write ? 2u : 0u);
            if (!perm_ok_stat(t, &st, need)) {
                result = -TUSHI_EACCES;
                goto fail;
            }
        }
        if (st.is_dir && can_write &&
            (flags & TUSHI_OPEN_WRITE_ONLY)) {
            result = -TUSHI_EISDIR;
            goto fail;
        }
        if ((flags & TUSHI_OPEN_TRUNC) && !st.is_dir) {
            int trc = tushifs_truncate(&g_fs, path, 0);
            if (trc != 0) {
                result = map_err(trc);
                goto fail;
            }
            rc = stat_locked(t, path, &st, &gen);
            if (rc != 0) {
                result = rc;
                goto fail;
            }
        }
        g_open[idx].offset = 0;
        g_open[idx].is_dir = st.is_dir;
        g_open[idx].can_read = can_read;
        g_open[idx].can_write = can_write;
        g_open[idx].inode = (uint32_t)st.inode;
        g_open[idx].generation = gen;
        g_open[idx].append = (flags & TUSHI_OPEN_APPEND) != 0;
        if (g_open[idx].append && !st.is_dir)
            g_open[idx].offset = st.size;
        str_copy(g_open[idx].path, path, PATH_MAX);
    }
    t->fds[slot] = idx;
    t->fd_flags[slot] = fd_flags;
    result = slot;
    goto out;
fail:
    g_open[idx].used = 0;
    g_open[idx].refs = 0;
out:
    mutex_unlock(&g_fs_mutex);
    mutex_unlock(t->fd_mutex);
    return result;
}

/* The fd is path-based; verify the path still names the same inode
 * so unlink+recreate cannot redirect an open fd (finding 8). */
static int fd_identity_ok(open_file_t *of)
{
    if (of->kind != OF_REG)
        return 1; /* virtual: snapshot/device, no path identity */
    tushifs_stat_t st;
    if (tushifs_stat(&g_fs, of->path, &st) != 0)
        return 0;
    return st.inode == of->inode && st.generation == of->generation;
}


/* Non-cryptographic xorshift for /dev/random + /dev/urandom
 * (same declared class as getrandom, SECURITY.md). Seeded
 * from TSC + tick + pid on first use. Caller holds g_fs_mutex. */
static uint64_t g_dev_random_state;
static void dev_random_fill(uint8_t *buf, uint64_t len)
{
    if (!g_dev_random_state) {
        uint32_t lo, hi;
        __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
        g_dev_random_state = ((uint64_t)hi << 32 | lo) ^
                             pit_ticks() * 0x9e3779b97f4a7c15ULL ^
                             (uint64_t)task_current()->id *
                                 0x2545f4914f6cdd1dULL;
        if (!g_dev_random_state)
            g_dev_random_state = 0x123456789abcdefULL;
    }
    for (uint64_t i = 0; i < len; i++) {
        g_dev_random_state ^= g_dev_random_state << 13;
        g_dev_random_state ^= g_dev_random_state >> 7;
        g_dev_random_state ^= g_dev_random_state << 17;
        buf[i] = (uint8_t)(g_dev_random_state >> 32);
    }
}

/* /dev/tty read: the serial console, same ring and line
 * behaviour as fd 0 (compat.c console_read_fd). Runs WITHOUT
 * g_fs_mutex (blocking); the pinned ref keeps the object. */
static int64_t tty_read(int nonblock, uint64_t user_buf,
                        uint64_t len)
{
    if (len == 0)
        return 0;
    int gate = tty_read_gate(task_current()); /* SIGTTIN (M16) */
    if (gate != 0)
        return gate;
    if (!user_range_writable(user_buf, len))
        return -TUSHI_EFAULT;
    if (nonblock && !serial_rx_available())
        return -TUSHI_EAGAIN;
    char buf[256];
    uint64_t want = len < sizeof(buf) ? len : sizeof(buf);
    task_t *t = task_current();
    for (;;) {
        uint64_t got = 0;
        uint64_t fl = hal_read_rflags();
        hal_cli();
        while (got < want) {
            int c = serial_rx_getc();
            if (c < 0)
                break;
            buf[got++] = (char)c;
            if (c == '\n' || c == '\r')
                break;
        }
        if (fl & (1ULL << 9))
            hal_sti();
        if (got > 0) {
            if (copy_to_user(user_buf, buf, got) != 0)
                return -TUSHI_EFAULT;
            return (int64_t)got;
        }
        if (signal_deliverable(t))
            return -TUSHI_EINTR;
        if (nonblock)
            return -TUSHI_EAGAIN;
        task_sleep(1);
    }
}
static int64_t tty_write(uint64_t user_buf, uint64_t len)
{
    char buf[512];
    uint64_t done = 0;
    serial_lock();
    while (done < len) {
        uint64_t chunk = len - done;
        if (chunk > sizeof(buf))
            chunk = sizeof(buf);
        if (copy_from_user(buf, user_buf + done, chunk) != 0) {
            serial_unlock();
            return done ? (int64_t)done : -TUSHI_EFAULT;
        }
        for (uint64_t i = 0; i < chunk; i++) {
            if (buf[i] == '\n')
                serial_putc('\r');
            serial_putc(buf[i]);
        }
        done += chunk;
    }
    serial_unlock();
    return (int64_t)done;
}

int64_t vfs_read_idx(int idx, uint64_t user_buf, uint64_t len)
{
    if (len > TUSHI_SYSCALL_MAX_TRANSFER)
        return -TUSHI_EINVAL;
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup_idx(idx);
    if (!of) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    if (of->is_dir) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EISDIR;
    }
    if (!of->can_read) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    if (of->kind == OF_PROC) {
        uint64_t avail = of->offset < of->vlen
                             ? of->vlen - of->offset
                             : 0;
        uint64_t n = len < avail ? len : avail;
        int64_t r = 0;
        if (n && copy_to_user(user_buf, of->vdata + of->offset,
                              n) != 0)
            r = -TUSHI_EFAULT;
        else {
            of->offset += n;
            r = (int64_t)n;
        }
        mutex_unlock(&g_fs_mutex);
        return r;
    }
    if (of->kind == OF_DEV) {
        int dev = of->dev_id;
        int nonblock = of->nonblock;
        if (dev == DEV_TTY) {
            mutex_unlock(&g_fs_mutex);
            return tty_read(nonblock, user_buf, len);
        }
        if (dev == DEV_NULL) {
            mutex_unlock(&g_fs_mutex);
            return 0; /* EOF */
        }
        static char zbuf[4096]; /* under g_fs_mutex */
        uint64_t done = 0;
        int64_t result = 0;
        while (done < len) {
            uint64_t chunk = len - done;
            if (chunk > sizeof(zbuf))
                chunk = sizeof(zbuf);
            if (dev == DEV_RANDOM || dev == DEV_URANDOM)
                dev_random_fill((uint8_t *)zbuf, chunk);
            else
                memset(zbuf, 0, chunk); /* zero / full */
            if (copy_to_user(user_buf + done, zbuf, chunk) != 0) {
                result = done ? (int64_t)done : -TUSHI_EFAULT;
                break;
            }
            done += chunk;
        }
        of->offset += done;
        mutex_unlock(&g_fs_mutex);
        return result ? result : (int64_t)done;
    }
    if (!fd_identity_ok(of)) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    static char buf[4096]; /* under g_fs_mutex */
    uint64_t done = 0;
    int64_t result = 0;
    while (done < len) {
        uint64_t chunk = len - done;
        if (chunk > sizeof(buf))
            chunk = sizeof(buf);
        uint64_t got = 0;
        int rc = tushifs_read(&g_fs, of->path, of->offset, buf, chunk,
                              &got);
        if (rc != 0) {
            result = done ? (int64_t)done : map_err(rc);
            break;
        }
        if (got == 0)
            break; /* EOF */
        if (copy_to_user(user_buf + done, buf, got) != 0) {
            result = done ? (int64_t)done : -TUSHI_EFAULT;
            break;
        }
        of->offset += got;
        done += got;
        if (got < chunk)
            break;
    }
    if (result == 0)
        result = (int64_t)done;
    mutex_unlock(&g_fs_mutex);
    return result;
}

int64_t vfs_write_idx(int idx, uint64_t user_buf, uint64_t len)
{
    if (len > TUSHI_SYSCALL_MAX_TRANSFER)
        return -TUSHI_EINVAL;
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup_idx(idx);
    if (!of) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    if (of->is_dir) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EISDIR;
    }
    if (!of->can_write) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    if (of->kind == OF_PROC) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EINVAL; /* proc files are read-only */
    }
    if (of->kind == OF_DEV) {
        int dev = of->dev_id;
        if (dev == DEV_TTY) {
            mutex_unlock(&g_fs_mutex);
            return tty_write(user_buf, len);
        }
        /* Validate the user buffer like a real copy would,
         * then discard (null/zero/random) or ENOSPC (full). */
        static char dbuf[512]; /* under g_fs_mutex */
        uint64_t done = 0;
        while (done < len) {
            uint64_t chunk = len - done;
            if (chunk > sizeof(dbuf))
                chunk = sizeof(dbuf);
            if (copy_from_user(dbuf, user_buf + done,
                               chunk) != 0) {
                mutex_unlock(&g_fs_mutex);
                return done ? (int64_t)done : -TUSHI_EFAULT;
            }
            done += chunk;
        }
        of->offset += done;
        mutex_unlock(&g_fs_mutex);
        if (dev == DEV_FULL && len > 0)
            return -TUSHI_ENOSPC;
        return (int64_t)done;
    }
    if (g_read_only) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EROFS;
    }
    if (!fd_identity_ok(of)) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    if (of->append) {
        tushifs_stat_t st;
        if (tushifs_stat(&g_fs, of->path, &st) == 0)
            of->offset = st.size;
    }
    static char buf[4096]; /* under g_fs_mutex */
    uint64_t done = 0;
    int64_t result = 0;
    while (done < len) {
        uint64_t chunk = len - done;
        if (chunk > sizeof(buf))
            chunk = sizeof(buf);
        if (copy_from_user(buf, user_buf + done, chunk) != 0) {
            result = done ? (int64_t)done : -TUSHI_EFAULT;
            break;
        }
        uint64_t wrote = 0;
        int rc = tushifs_write(&g_fs, of->path, of->offset, buf, chunk,
                               &wrote);
        of->offset += wrote;
        done += wrote;
        if (rc != 0) {
            result = done ? (int64_t)done : map_err(rc);
            break;
        }
        if (wrote < chunk)
            break;
    }
    if (result == 0)
        result = (int64_t)done;
    mutex_unlock(&g_fs_mutex);
    return result;
}

int64_t vfs_seek_idx(int idx, int64_t offset, int whence)
{
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup_idx(idx);
    if (!of) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    if (of->kind == OF_DEV && of->dev_id == DEV_TTY) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_ESPIPE; /* serial console is not seekable */
    }
    int64_t base;
    if (whence == TUSHI_SEEK_SET) {
        base = 0;
    } else if (whence == TUSHI_SEEK_CUR) {
        base = (int64_t)of->offset;
    } else if (whence == TUSHI_SEEK_END) {
        if (of->kind == OF_PROC) {
            base = (int64_t)of->vlen;
        } else if (of->kind == OF_DEV) {
            base = 0; /* devices have no end */
        } else {
            tushifs_stat_t st;
            int rc = tushifs_stat(&g_fs, of->path, &st);
            if (rc != 0) {
                mutex_unlock(&g_fs_mutex);
                return map_err(rc);
            }
            base = (int64_t)st.size;
        }
    } else {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EINVAL;
    }
    if ((offset > 0 && base > INT64_MAX - offset) ||
        (offset < 0 && base < INT64_MIN - offset)) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EINVAL;
    }
    int64_t pos = base + offset;
    if (pos < 0) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EINVAL;
    }
    of->offset = (uint64_t)pos;
    mutex_unlock(&g_fs_mutex);
    return pos;
}

int vfs_stat_path(task_t *t, const char *path, tushi_stat_t *out);
int64_t vfs_stat(task_t *t, uint64_t user_path, uint64_t user_buf)
{
    char path[PATH_MAX];
    int rc = resolve_user_path(t, user_path, path);
    if (rc != 0)
        return rc;
    tushi_stat_t out;
    rc = vfs_stat_path(t, path, &out);
    if (rc != 0)
        return rc;
    if (copy_to_user(user_buf, &out, sizeof(out)) != 0)
        return -TUSHI_EFAULT;
    return 0;
}

struct list2_ctx {
    char *buf;
    uint64_t cap;
    uint64_t len;
};
static int list2_cb(void *ctx, const char *name, int type,
                    uint64_t size)
{
    (void)size;
    struct list2_ctx *lc = ctx;
    uint64_t n = kstrlen(name);
    if (lc->len + n + 2 > lc->cap)
        return 1; /* stop: buffer full */
    for (uint64_t i = 0; i < n; i++)
        lc->buf[lc->len++] = name[i];
    if (type == TUSHI_TYPE_DIR)
        lc->buf[lc->len++] = '/';
    else if (type == TUSHI_TYPE_LINK)
        lc->buf[lc->len++] = '@';
    lc->buf[lc->len++] = '\n';
    return 0;
}
static int list_proc_cb(void *ctx, const char *name, int type)
{
    return list2_cb(ctx, name, type, 0);
}

int64_t vfs_listdir(task_t *t, uint64_t user_path, uint64_t user_buf,
                    uint64_t len)
{
    if (len > TUSHI_SYSCALL_MAX_TRANSFER)
        return -TUSHI_EINVAL;
    char path[PATH_MAX];
    int rc = resolve_user_path(t, user_path, path);
    if (rc != 0)
        return rc;
    char buf[4096]; /* per-call: no cross-process race */
    uint64_t cap = len < sizeof(buf) ? len : sizeof(buf);
    struct list2_ctx lc = {buf, cap, 0};
    mutex_lock(&g_fs_mutex);
    char resolved[PATH_MAX];
    rc = resolve_links(t, path, 1, resolved);
    tushi_stat_t st;
    if (rc == 0)
        rc = stat_locked(t, resolved, &st, NULL);
    if (rc == 0 && !st.is_dir)
        rc = -TUSHI_ENOTDIR;
    if (rc == 0 && !perm_ok_stat(t, &st, 5)) /* r+x */
        rc = -TUSHI_EACCES;
    if (rc == 0) {
        if (is_proc_path(resolved)) {
            procfs_ref_t ref;
            rc = procfs_parse(t, resolved, &ref);
            if (rc == 0) {
                rc = procfs_list(t, &ref, list_proc_cb, &lc);
                if (rc == 1)
                    rc = 0; /* buffer full: truncated listing */
            }
        } else if (is_virtual(resolved)) { /* /dev */
            for (int i = 0; i < DEV_COUNT; i++)
                if (list2_cb(&lc, devfs_table[i].name,
                             TUSHI_TYPE_CHAR, 0) != 0)
                    break;
            rc = 0;
        } else {
            int trc = tushifs_list2(&g_fs, resolved, list2_cb,
                                    &lc);
            rc = (trc == 0 || trc == 1) ? 0 : map_err(trc);
        }
    }
    mutex_unlock(&g_fs_mutex);
    if (rc != 0)
        return rc;
    uint64_t n = lc.len < len ? lc.len : len;
    if (copy_to_user(user_buf, buf, n) != 0)
        return -TUSHI_EFAULT;
    return (int64_t)n;
}

/* ---------------- M5: chmod/mkdir/unlink + kernel helpers -------- */
int64_t vfs_chmod_path(task_t *t, const char *path, uint32_t perms);
int64_t vfs_mkdir_path(task_t *t, const char *path, int mode);
int64_t vfs_unlink_path(task_t *t, const char *path, int want_dir);

int64_t vfs_chmod(task_t *t, uint64_t user_path, uint64_t perms)
{
    char path[PATH_MAX];
    int rc = resolve_user_path(t, user_path, path);
    if (rc != 0)
        return rc;
    return vfs_chmod_path(t, path, (uint32_t)perms);
}

int64_t vfs_mkdir(task_t *t, uint64_t user_path)
{
    char path[PATH_MAX];
    int rc = resolve_user_path(t, user_path, path);
    if (rc != 0)
        return rc;
    return vfs_mkdir_path(t, path, -1);
}

int64_t vfs_unlink(task_t *t, uint64_t user_path)
{
    char path[PATH_MAX];
    int rc = resolve_user_path(t, user_path, path);
    if (rc != 0)
        return rc;
    return vfs_unlink_path(t, path, -1);
}

/* Kernel helpers follow symlinks (exec of a symlink, PT_INTERP
 * through a link) with a root fake task for ancestor checks;
 * the caller enforces the real uid/gid permission on the
 * target. Virtual targets stat fine but cannot be read as a
 * program image (EACCES). */
static task_t kernel_fake_task(void)
{
    task_t fake;
    memset(&fake, 0, sizeof(fake));
    fake.id = 1;
    fake.uid = 0;
    fake.gid = 0;
    return fake;
}

int vfs_stat_kernel(const char *path, tushi_stat_t *out)
{
    task_t fake = kernel_fake_task();
    mutex_lock(&g_fs_mutex);
    char resolved[PATH_MAX];
    int rc = resolve_links(&fake, path, 1, resolved);
    if (rc == 0)
        rc = stat_locked(&fake, resolved, out, NULL);
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int64_t vfs_read_file_kernel(const char *path, void *buf, uint64_t cap)
{
    task_t fake = kernel_fake_task();
    mutex_lock(&g_fs_mutex);
    char resolved[PATH_MAX];
    int rc = resolve_links(&fake, path, 1, resolved);
    tushi_stat_t st;
    if (rc == 0)
        rc = stat_locked(&fake, resolved, &st, NULL);
    if (rc == 0 && is_virtual(resolved))
        rc = -TUSHI_EACCES; /* no program image in /proc or /dev */
    if (rc == 0 && st.is_dir)
        rc = -TUSHI_EISDIR;
    if (rc == 0 && st.size > cap)
        rc = -TUSHI_ENOMEM;
    uint64_t got = 0;
    if (rc == 0) {
        int trc = tushifs_read(&g_fs, resolved, 0, buf, st.size,
                               &got);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    mutex_unlock(&g_fs_mutex);
    if (rc != 0)
        return rc;
    if (got != st.size)
        return -TUSHI_EIO;
    return (int64_t)got;
}

int vfs_chmod_kernel(const char *path, uint32_t perms)
{
    if (g_read_only)
        return -TUSHI_EROFS;
    task_t fake = kernel_fake_task();
    mutex_lock(&g_fs_mutex);
    char resolved[PATH_MAX];
    int rc = resolve_links(&fake, path, 1, resolved);
    if (rc == 0 && is_virtual(resolved))
        rc = -TUSHI_EROFS;
    if (rc == 0) {
        int trc = tushifs_chmod(&g_fs, resolved,
                                (uint16_t)(perms & 07777u));
        rc = trc == 0 ? 0 : map_err(trc);
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}

/* ---------------- M11 fase 5: fd helpers ---------------- */

int vfs_fstat_idx(int idx, tushi_stat_t *out)
{
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup_idx(idx);
    if (!of) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    if (of->kind != OF_REG) {
        *out = of->vst; /* snapshot stat from open (M14) */
        mutex_unlock(&g_fs_mutex);
        return 0;
    }
    tushifs_stat_t st;
    int rc = tushifs_stat(&g_fs, of->path, &st);
    mutex_unlock(&g_fs_mutex);
    if (rc != 0)
        return map_err(rc);
    memset(out, 0, sizeof(*out));
    out->size = st.size;
    out->inode = st.inode;
    out->is_dir = st.is_dir;
    out->perms = st.perms;
    out->owner_uid = st.owner_uid;
    out->owner_gid = st.owner_gid;
    out->type = st.type;
    out->atime_sec = st.atime.sec;
    out->atime_nsec = st.atime.nsec;
    out->mtime_sec = st.mtime.sec;
    out->mtime_nsec = st.mtime.nsec;
    out->ctime_sec = st.ctime.sec;
    out->ctime_nsec = st.ctime.nsec;
    return 0;
}

int vfs_fd_info_idx(int idx)
{
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup_idx(idx);
    int info = -1;
    if (of)
        info = (of->can_read ? 1 : 0) | (of->can_write ? 2 : 0) |
               (of->is_dir ? 4 : 0) | (of->append ? 8 : 0) |
               (of->kind == OF_DEV && of->dev_id == DEV_TTY
                    ? 16
                    : 0) |
               (of->kind != OF_REG ? 32 : 0); /* virtual proc/dev */
    mutex_unlock(&g_fs_mutex);
    return info;
}

int vfs_fd_is_tty_idx(int idx)
{
    return (vfs_fd_info_idx(idx) & 16) != 0;
}

void vfs_fd_set_nonblock_idx(int idx, int on)
{
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup_idx(idx);
    if (of)
        of->nonblock = on;
    mutex_unlock(&g_fs_mutex);
}

int64_t vfs_pread_idx(int idx, void *buf, uint64_t len,
                      uint64_t offset)
{
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup_idx(idx);
    if (!of) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    if (of->is_dir) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EISDIR;
    }
    if (!of->can_read) {
        /* Review: pread/mmap-file must not read through a
         * write-only fd (open checked write perm only). */
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    if (of->kind == OF_PROC) {
        uint64_t avail = offset < of->vlen ? of->vlen - offset
                                           : 0;
        uint64_t n = len < avail ? len : avail;
        memcpy(buf, of->vdata + offset, (size_t)n);
        mutex_unlock(&g_fs_mutex);
        return (int64_t)n;
    }
    if (of->kind == OF_DEV) {
        int dev = of->dev_id;
        mutex_unlock(&g_fs_mutex);
        if (dev == DEV_TTY)
            return -TUSHI_ESPIPE;
        if (dev == DEV_NULL)
            return 0;
        if (dev == DEV_RANDOM || dev == DEV_URANDOM) {
            mutex_lock(&g_fs_mutex);
            dev_random_fill(buf, len);
            mutex_unlock(&g_fs_mutex);
        } else {
            memset(buf, 0, (size_t)len); /* zero / full */
        }
        return (int64_t)len;
    }
    if (!fd_identity_ok(of)) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    uint64_t got = 0;
    int rc = tushifs_read(&g_fs, of->path, offset, buf, len, &got);
    mutex_unlock(&g_fs_mutex);
    if (rc != 0)
        return map_err(rc);
    return (int64_t)got;
}

struct dent_ctx {
    char names[64][52];
    uint8_t type[64]; /* TUSHI_TYPE_* */
    int count;
    int overflow;
};
static int dent_cb(void *ctx, const char *name, int type,
                   uint64_t size)
{
    (void)size;
    struct dent_ctx *dc = ctx;
    if (dc->count >= 64) {
        dc->overflow = 1;
        return 1;
    }
    int i = dc->count++;
    int j = 0;
    while (name[j] && j < 51) {
        dc->names[i][j] = name[j];
        j++;
    }
    dc->names[i][j] = '\0';
    dc->type[i] = (uint8_t)type;
    return 0;
}
static int dent_proc_cb(void *ctx, const char *name, int type)
{
    return dent_cb(ctx, name, type, 0);
}

int64_t vfs_getdents64_idx(int idx, uint64_t user_buf, uint64_t len)
{
    if (len < 32)
        return -TUSHI_EINVAL;
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup_idx(idx);
    if (!of) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    if (!of->is_dir) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_ENOTDIR;
    }
    if (!of->can_read) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    /* Collect entries (dirs here are small; cap declared: a
     * directory with >64 entries returns the first 64 then EOF,
     * which the compat matrix documents). */
    struct dent_ctx dc;
    dc.count = 0;
    dc.overflow = 0;
    char path[PATH_MAX];
    str_copy(path, of->path, PATH_MAX);
    int kind = of->kind;
    uint64_t cookie = of->offset;
    int rc = 0;
    if (kind == OF_PROC) {
        procfs_ref_t ref;
        rc = procfs_parse(task_current(), path, &ref);
        if (rc == 0) {
            rc = procfs_list(task_current(), &ref, dent_proc_cb,
                             &dc);
            if (rc == 1)
                rc = 0;
        }
    } else if (kind == OF_DEV) {
        for (int i = 0; i < DEV_COUNT; i++)
            dent_cb(&dc, devfs_table[i].name, TUSHI_TYPE_CHAR, 0);
    } else {
        if (!fd_identity_ok(of))
            rc = -TUSHI_EBADF;
        else {
            int trc = tushifs_list2(&g_fs, path, dent_cb, &dc);
            rc = (trc == 0 || trc == 1) ? 0 : map_err(trc);
        }
    }
    mutex_unlock(&g_fs_mutex);
    if (rc != 0)
        return rc;
    uint64_t done = 0;
    uint64_t ent = cookie;
    while (ent < (uint64_t)dc.count) {
        const char *name = dc.names[ent];
        uint64_t nlen = kstrlen(name);
        uint64_t reclen = (19 + nlen + 1 + 7) & ~7ULL;
        if (done + reclen > len)
            break;
        uint8_t rec[96];
        memset(rec, 0, sizeof(rec));
        uint64_t ino = ent + 2; /* stable within one listing */
        int64_t off = (int64_t)(ent + 1);
        uint16_t rl = (uint16_t)reclen;
        memcpy(rec + 0, &ino, 8);
        memcpy(rec + 8, &off, 8);
        memcpy(rec + 16, &rl, 2);
        rec[18] = dc.type[ent] == TUSHI_TYPE_DIR ? 4    /* DT_DIR */
                  : dc.type[ent] == TUSHI_TYPE_LINK ? 10 /* DT_LNK */
                  : dc.type[ent] == TUSHI_TYPE_CHAR ? 2  /* DT_CHR */
                                                    : 8; /* DT_REG */
        memcpy(rec + 19, name, (size_t)nlen + 1);
        if (copy_to_user(user_buf + done, rec, reclen) != 0)
            return done ? (int64_t)done : -TUSHI_EFAULT;
        done += reclen;
        ent++;
    }
    if (done == 0 && ent < (uint64_t)dc.count)
        return -TUSHI_EINVAL; /* buffer too small for one record */
    mutex_lock(&g_fs_mutex);
    of = fd_lookup_idx(idx);
    if (of)
        of->offset = ent;
    mutex_unlock(&g_fs_mutex);
    return (int64_t)done;
}

/* ---------------- M12: kernel-path operations ----------------
 * Paths are absolute normalized (resolve_user_path / dirfd join
 * in the syscall layer). Permission rules match the user-path
 * entry points: ancestors execute, parent write+execute for
 * create/unlink/rename, owner bits for access/truncate. */

static int stat_path_follow(task_t *t, const char *path,
                            tushi_stat_t *out, int follow,
                            uint32_t *gen_out)
{
    mutex_lock(&g_fs_mutex);
    char resolved[PATH_MAX];
    int rc = resolve_links(t, path, follow, resolved);
    if (rc == 0)
        rc = ancestors_ok(t, resolved);
    if (rc == 0)
        rc = stat_locked(t, resolved, out, gen_out);
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int vfs_stat_path(task_t *t, const char *path, tushi_stat_t *out)
{
    return stat_path_follow(t, path, out, 1, NULL);
}

int vfs_stat_identity_path(task_t *t, const char *path,
                           tushi_stat_t *out, uint32_t *gen_out)
{
    return stat_path_follow(t, path, out, 1, gen_out);
}

int vfs_lstat_path(task_t *t, const char *path, tushi_stat_t *out)
{
    return stat_path_follow(t, path, out, 0, NULL);
}

int vfs_resolve_path(task_t *t, const char *path, char *out,
                     int cap, int follow_final)
{
    mutex_lock(&g_fs_mutex);
    char resolved[PATH_MAX];
    int rc = resolve_links(t, path, follow_final, resolved);
    mutex_unlock(&g_fs_mutex);
    if (rc != 0)
        return rc;
    if (str_len128(resolved) >= cap)
        return -TUSHI_EINVAL;
    str_copy(out, resolved, cap);
    return 0;
}

int vfs_perm_ok(task_t *t, const tushi_stat_t *st, uint32_t need)
{
    return perm_ok_stat(t, st, need);
}

int64_t vfs_access_path(task_t *t, const char *path, uint32_t need,
                        int follow)
{
    mutex_lock(&g_fs_mutex);
    char resolved[PATH_MAX];
    int rc = resolve_links(t, path, follow, resolved);
    tushi_stat_t st;
    if (rc == 0)
        rc = ancestors_ok(t, resolved);
    if (rc == 0)
        rc = stat_locked(t, resolved, &st, NULL);
    if (rc == 0 && need && !perm_ok_stat(t, &st, need))
        rc = -TUSHI_EACCES;
    /* access(W_OK) on a read-only root fails like Linux. */
    if (rc == 0 && (need & 2u) && g_read_only &&
        !is_virtual(resolved))
        rc = -TUSHI_EROFS;
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int64_t vfs_mkdir_path(task_t *t, const char *path, int mode)
{
    if (g_read_only && !is_virtual(path))
        return -TUSHI_EROFS;
    mutex_lock(&g_fs_mutex);
    char resolved[PATH_MAX];
    int rc = resolve_links(t, path, 0, resolved);
    if (rc == 0)
        rc = parent_write_ok(t, resolved);
    if (rc == 0) {
        int trc = tushifs_create_owner_gid(&g_fs, resolved, 1,
                                           (uint32_t)t->uid,
                                           (uint32_t)t->gid);
        rc = trc == 0 ? 0 : map_err(trc);
        if (rc == 0 && mode >= 0) {
            trc = tushifs_chmod(&g_fs, resolved,
                                (uint16_t)(mode & ~t->umask &
                                           07777));
            rc = trc == 0 ? 0 : map_err(trc);
        }
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int64_t vfs_mkdir_kernel(const char *path, int mode, int uid,
                         int gid)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    if (g_read_only)
        return -TUSHI_EROFS;
    mutex_lock(&g_fs_mutex);
    int trc = tushifs_create_owner_gid(&g_fs, path, 1,
                                       (uint32_t)uid,
                                       (uint32_t)gid);
    int rc = trc == 0 ? 0 : map_err(trc);
    if (rc == 0 && mode >= 0) {
        trc = tushifs_chmod(&g_fs, path, (uint16_t)(mode & 0777));
        rc = trc == 0 ? 0 : map_err(trc);
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}

/* want_dir: 1 = rmdir semantics (target must be a directory),
 * 0 = unlink semantics (directory target is EISDIR), -1 = legacy
 * native behaviour (either). Symlinks are unlinked themselves,
 * never their target (M14); sticky dirs enforce ownership. */
int64_t vfs_unlink_path(task_t *t, const char *path, int want_dir)
{
    if (g_read_only && !is_virtual(path))
        return -TUSHI_EROFS;
    mutex_lock(&g_fs_mutex);
    char resolved[PATH_MAX];
    int rc = resolve_links(t, path, 0, resolved);
    if (rc == 0)
        rc = parent_write_ok(t, resolved);
    tushi_stat_t st;
    if (rc == 0)
        rc = stat_locked(t, resolved, &st, NULL);
    if (rc == 0 && want_dir == 1 && !st.is_dir)
        rc = -TUSHI_ENOTDIR;
    if (rc == 0 && want_dir == 0 && st.is_dir)
        rc = -TUSHI_EISDIR;
    if (rc == 0)
        rc = sticky_ok(t, resolved);
    if (rc == 0) {
        int trc = tushifs_unlink(&g_fs, resolved);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int64_t vfs_symlink_path(task_t *t, const char *target,
                         const char *path)
{
    if (!target || !target[0])
        return -TUSHI_ENOENT; /* Linux: empty target */
    if (g_read_only && !is_virtual(path))
        return -TUSHI_EROFS;
    mutex_lock(&g_fs_mutex);
    char resolved[PATH_MAX];
    int rc = resolve_links(t, path, 0, resolved);
    if (rc == 0)
        rc = parent_write_ok(t, resolved);
    if (rc == 0) {
        int trc = tushifs_symlink(&g_fs, resolved, target,
                                  (uint32_t)t->uid,
                                  (uint32_t)t->gid);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}

/* Returns full target length (>= 0) or negative TUSHI_E*.
 * buf receives min(cap, length) bytes, no NUL added. */
int64_t vfs_readlink_path(task_t *t, const char *path, char *buf,
                          int cap)
{
    mutex_lock(&g_fs_mutex);
    char resolved[PATH_MAX];
    int rc = resolve_links(t, path, 0, resolved);
    tushi_stat_t st;
    if (rc == 0)
        rc = ancestors_ok(t, resolved);
    if (rc == 0)
        rc = stat_locked(t, resolved, &st, NULL);
    int64_t result;
    if (rc != 0) {
        result = rc;
    } else if (st.type != TUSHI_TYPE_LINK) {
        result = -TUSHI_EINVAL;
    } else if (is_virtual(resolved)) {
        /* Only /proc/self is a virtual link. */
        char target[16];
        char rev[12];
        int k = 0;
        int pid = t->tgid;
        int n = 0;
        if (pid == 0)
            rev[n++] = '0';
        while (pid > 0) {
            rev[n++] = (char)('0' + pid % 10);
            pid /= 10;
        }
        while (n)
            target[k++] = rev[--n];
        target[k] = '\0';
        int full = k;
        int m = full < cap ? full : cap;
        for (int i = 0; i < m; i++)
            buf[i] = target[i];
        result = full;
    } else {
        char target[PATH_MAX];
        uint64_t tl = 0;
        int trc = tushifs_readlink(&g_fs, resolved, target,
                                   sizeof(target), &tl);
        if (trc != 0) {
            result = map_err(trc);
        } else {
            int m = (int)tl < cap ? (int)tl : cap;
            for (int i = 0; i < m; i++)
                buf[i] = target[i];
            result = (int64_t)tl;
        }
    }
    mutex_unlock(&g_fs_mutex);
    return result;
}

/* Rewrite a stored path under a renamed prefix (open files and
 * task cwds follow the inode's new name, like Linux). Returns
 * 0 when the path matched the prefix but the rewritten name
 * does not fit: callers must invalidate explicitly (cwd) or
 * rely on the identity check (open fd -> EBADF), never leave a
 * silently stale path in use (review M2). */
static int rename_rewrite(char *path, const char *old_path,
                          const char *new_path)
{
    int olen = 0;
    while (old_path[olen])
        olen++;
    int i = 0;
    while (i < olen && path[i] == old_path[i])
        i++;
    if (i != olen || (path[olen] != '\0' && path[olen] != '/'))
        return 1; /* not under the renamed prefix */
    char tmp[PATH_MAX];
    int nlen = 0;
    while (new_path[nlen])
        nlen++;
    int suffix = 0;
    while (path[olen + suffix])
        suffix++;
    if (nlen + suffix >= PATH_MAX)
        return 0; /* overflow: caller invalidates */
    for (i = 0; i < nlen; i++)
        tmp[i] = new_path[i];
    for (i = 0; i < suffix; i++)
        tmp[nlen + i] = path[olen + i];
    tmp[nlen + suffix] = '\0';
    for (i = 0; i <= nlen + suffix; i++)
        path[i] = tmp[i];
    return 1;
}

int64_t vfs_rename_path(task_t *t, const char *old_path,
                        const char *new_path)
{
    if (g_read_only && !is_virtual(old_path) &&
        !is_virtual(new_path))
        return -TUSHI_EROFS;
    mutex_lock(&g_fs_mutex);
    char oldr[PATH_MAX], newr[PATH_MAX];
    int rc = resolve_links(t, old_path, 0, oldr);
    if (rc == 0)
        rc = resolve_links(t, new_path, 0, newr);
    if (rc == 0)
        rc = parent_write_ok(t, oldr);
    if (rc == 0)
        rc = parent_write_ok(t, newr);
    if (rc == 0)
        rc = sticky_ok(t, oldr);
    if (rc == 0)
        rc = sticky_ok(t, newr); /* replacing in sticky dir */
    if (rc == 0) {
        int trc = tushifs_rename(&g_fs, oldr, newr);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    if (rc == 0) {
        for (int i = 0; i < OPEN_MAX; i++)
            if (g_open[i].used && g_open[i].kind == OF_REG)
                rename_rewrite(g_open[i].path, oldr, newr);
        for (int i = 0; i < TASK_MAX; i++) {
            task_t *o = task_by_index(i);
            if (o && o->cwd[0] && !is_virtual(o->cwd) &&
                !rename_rewrite(o->cwd, oldr, newr))
                o->cwd_valid = 0; /* explicit, under fs mutex */
        }
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int64_t vfs_truncate_path(task_t *t, const char *path, uint64_t len)
{
    mutex_lock(&g_fs_mutex);
    char resolved[PATH_MAX];
    int rc = resolve_links(t, path, 1, resolved);
    tushi_stat_t st;
    if (rc == 0)
        rc = ancestors_ok(t, resolved);
    if (rc == 0)
        rc = stat_locked(t, resolved, &st, NULL);
    if (rc == 0 && st.is_dir)
        rc = -TUSHI_EISDIR;
    if (rc == 0 && !perm_ok_stat(t, &st, 2))
        rc = -TUSHI_EACCES;
    if (rc == 0 && is_virtual(resolved)) {
        /* truncate(/dev/null) is a no-op on Linux; proc files
         * failed the write-permission check above (non-root). */
        rc = is_proc_path(resolved) ? -TUSHI_EINVAL : 0;
    } else if (rc == 0 && g_read_only) {
        rc = -TUSHI_EROFS;
    } else if (rc == 0) {
        int trc = tushifs_truncate(&g_fs, resolved, len);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int64_t vfs_ftruncate_idx(int idx, uint64_t len)
{
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup_idx(idx);
    if (!of) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    if (of->is_dir) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EINVAL; /* Linux ftruncate on dir fd */
    }
    if (!of->can_write) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EINVAL; /* Linux: not opened for writing */
    }
    if (of->kind == OF_PROC ||
        (of->kind == OF_DEV && of->dev_id == DEV_TTY)) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EINVAL;
    }
    if (of->kind == OF_DEV) {
        mutex_unlock(&g_fs_mutex);
        return 0; /* ftruncate on /dev/null etc: no-op */
    }
    if (g_read_only) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EROFS;
    }
    if (!fd_identity_ok(of)) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    int trc = tushifs_truncate(&g_fs, of->path, len);
    mutex_unlock(&g_fs_mutex);
    return trc == 0 ? 0 : map_err(trc);
}

/* fsync/fdatasync: mutations already flush; this flushes the
 * device cache again. Char devices are EINVAL like Linux,
 * proc files succeed (nothing to flush). */
int64_t vfs_fsync_idx(int idx)
{
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup_idx(idx);
    if (!of) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    if (of->kind == OF_DEV) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EINVAL;
    }
    if (of->kind == OF_PROC) {
        mutex_unlock(&g_fs_mutex);
        return 0;
    }
    int trc = tushifs_sync(&g_fs);
    mutex_unlock(&g_fs_mutex);
    return trc == 0 ? 0 : map_err(trc);
}

/* Path of an open directory fd (dirfd base, M12/M14). The
 * stored path is symlink-resolved at open; virtual dirs
 * (/proc, /dev, /proc/<pid>) work as dirfd bases because
 * joins re-resolve through the overlay. */
static int fd_path_common(int idx, char *out, int cap,
                          int want_dir)
{
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup_idx(idx);
    if (!of) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    if (want_dir && !of->is_dir) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_ENOTDIR;
    }
    if (!fd_identity_ok(of)) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    int i = 0;
    while (of->path[i] && i < cap - 1) {
        out[i] = of->path[i];
        i++;
    }
    out[i] = '\0';
    mutex_unlock(&g_fs_mutex);
    return of->path[i] ? -TUSHI_EINVAL : 0;
}

/* pwrite without moving the fd offset. Kernel buffer in. */
int64_t vfs_pwrite_idx(int idx, const void *buf, uint64_t len,
                       uint64_t offset)
{
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup_idx(idx);
    if (!of) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    if (of->is_dir) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EISDIR;
    }
    if (!of->can_write) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    if (of->kind == OF_PROC) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EINVAL;
    }
    if (of->kind == OF_DEV) {
        int dev = of->dev_id;
        mutex_unlock(&g_fs_mutex);
        if (dev == DEV_TTY)
            return -TUSHI_ESPIPE;
        if (dev == DEV_FULL && len > 0)
            return -TUSHI_ENOSPC;
        return (int64_t)len; /* discard */
    }
    if (g_read_only) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EROFS;
    }
    if (!fd_identity_ok(of)) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    uint64_t wrote = 0;
    int rc = tushifs_write(&g_fs, of->path, offset, buf, len, &wrote);
    mutex_unlock(&g_fs_mutex);
    if (rc != 0 && wrote == 0)
        return map_err(rc);
    return (int64_t)wrote;
}

int64_t vfs_chmod_path(task_t *t, const char *path, uint32_t perms)
{
    if (g_read_only && !is_virtual(path))
        return -TUSHI_EROFS;
    mutex_lock(&g_fs_mutex);
    char resolved[PATH_MAX];
    int rc = resolve_links(t, path, 1, resolved);
    tushi_stat_t st;
    if (rc == 0)
        rc = ancestors_ok(t, resolved);
    if (rc == 0)
        rc = stat_locked(t, resolved, &st, NULL);
    if (rc == 0 && is_virtual(resolved))
        rc = -TUSHI_EROFS; /* virtual namespace is read-only */
    if (rc == 0 && t->uid != 0 && (uint32_t)t->uid != st.owner_uid)
        rc = -TUSHI_EPERM;
    if (rc == 0) {
        int trc = tushifs_chmod(&g_fs, resolved,
                                (uint16_t)(perms & 07777u));
        rc = trc == 0 ? 0 : map_err(trc);
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int64_t vfs_chown_path(task_t *t, const char *path, int uid, int gid,
                       int follow)
{
    if (g_read_only && !is_virtual(path))
        return -TUSHI_EROFS;
    if (t->uid != 0)
        return -TUSHI_EPERM; /* no chown privilege for users */
    mutex_lock(&g_fs_mutex);
    char resolved[PATH_MAX];
    int rc = resolve_links(t, path, follow, resolved);
    tushi_stat_t st;
    if (rc == 0)
        rc = ancestors_ok(t, resolved);
    if (rc == 0)
        rc = stat_locked(t, resolved, &st, NULL);
    if (rc == 0 && is_virtual(resolved))
        rc = -TUSHI_EROFS;
    if (rc == 0) {
        int trc = tushifs_chown(&g_fs, resolved,
                                uid < 0 ? st.owner_uid
                                        : (uint32_t)uid,
                                gid < 0 ? st.owner_gid
                                        : (uint32_t)gid);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}

/* Shared utimens permission + apply step. Caller holds
 * g_fs_mutex and has stat'ed the target (st) at resolved path. */
static int utimens_apply_locked(task_t *t, const char *resolved,
                                const tushi_stat_t *st,
                                int atime_mode,
                                const tushifs_time_t *atime,
                                int mtime_mode,
                                const tushifs_time_t *mtime)
{
    if (atime_mode == VFS_TIME_KEEP && mtime_mode == VFS_TIME_KEEP)
        return 0; /* UTIME_OMIT both: existence checked, no-op */
    int owner = t->uid == 0 || (uint32_t)t->uid == st->owner_uid;
    if (atime_mode == VFS_TIME_SET || mtime_mode == VFS_TIME_SET) {
        if (!owner)
            return -TUSHI_EPERM; /* explicit times: owner only */
    } else if (!owner && !perm_ok_stat(t, st, 2)) {
        return -TUSHI_EACCES; /* set-to-now: write perm or owner */
    }
    tushifs_time_t now, a, m;
    const tushifs_time_t *ap = NULL, *mp = NULL;
    if (atime_mode == VFS_TIME_NOW || mtime_mode == VFS_TIME_NOW)
        vfs_realtime_now(&now.sec, &now.nsec);
    if (atime_mode == VFS_TIME_SET) {
        a = *atime;
        ap = &a;
    } else if (atime_mode == VFS_TIME_NOW) {
        a = now;
        ap = &a;
    }
    if (mtime_mode == VFS_TIME_SET) {
        m = *mtime;
        mp = &m;
    } else if (mtime_mode == VFS_TIME_NOW) {
        m = now;
        mp = &m;
    }
    int trc = tushifs_set_times(&g_fs, resolved, ap, mp);
    return trc == 0 ? 0 : map_err(trc);
}

int64_t vfs_utimens_path(task_t *t, const char *path, int follow,
                         int atime_mode,
                         const tushifs_time_t *atime,
                         int mtime_mode,
                         const tushifs_time_t *mtime)
{
    if (g_read_only && !is_virtual(path))
        return -TUSHI_EROFS;
    mutex_lock(&g_fs_mutex);
    char resolved[PATH_MAX];
    int rc = resolve_links(t, path, follow, resolved);
    tushi_stat_t st;
    if (rc == 0)
        rc = ancestors_ok(t, resolved);
    if (rc == 0)
        rc = stat_locked(t, resolved, &st, NULL);
    if (rc == 0 && is_virtual(resolved))
        rc = -TUSHI_EROFS; /* virtual namespace is read-only */
    if (rc == 0 && g_read_only)
        rc = -TUSHI_EROFS;
    if (rc == 0)
        rc = utimens_apply_locked(t, resolved, &st, atime_mode,
                                  atime, mtime_mode, mtime);
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int64_t vfs_utimens_idx(task_t *t, int idx,
                        int atime_mode,
                        const tushifs_time_t *atime,
                        int mtime_mode,
                        const tushifs_time_t *mtime)
{
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup_idx(idx);
    if (!of) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    if (of->kind != OF_REG) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EROFS; /* /proc//dev fd: read-only */
    }
    if (g_read_only) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EROFS;
    }
    if (!fd_identity_ok(of)) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    tushi_stat_t st;
    int rc = stat_locked(t, of->path, &st, NULL);
    if (rc == 0)
        rc = utimens_apply_locked(t, of->path, &st, atime_mode,
                                  atime, mtime_mode, mtime);
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int vfs_fd_path_idx(int idx, char *out, int cap)
{
    return fd_path_common(idx, out, cap, 1);
}
int vfs_fd_path_any_idx(int idx, char *out, int cap)
{
    return fd_path_common(idx, out, cap, 0);
}

/* ---------------- cwd identity (review M2) ----------------
 * All cwd reads/writes that matter happen under g_fs_mutex, the
 * same lock rename holds while rewriting cwds, so a cwd string
 * is never observed torn. Identity (inode+generation) is
 * captured at chdir and revalidated on every relative resolve
 * and getcwd. */

static int cwd_same_process(task_t *a, task_t *b)
{
    return a == b ||
           (a->is_user && b->is_user && a->tgid == b->tgid &&
            a->proc == b->proc);
}

int vfs_cwd_set(task_t *t, const char *path)
{
    mutex_lock(&g_fs_mutex);
    /* chdir follows symlinks and stores the physical path
     * (getcwd is physical, like Linux); /proc and /dev are
     * valid cwds (M14). */
    char resolved[PATH_MAX];
    int rc = resolve_links(t, path, 1, resolved);
    tushi_stat_t st;
    uint32_t gen = 0;
    if (rc == 0)
        rc = ancestors_ok(t, resolved);
    if (rc == 0)
        rc = stat_locked(t, resolved, &st, &gen);
    if (rc == 0 && !st.is_dir)
        rc = -TUSHI_ENOTDIR;
    if (rc == 0 && !perm_ok_stat(t, &st, 1))
        rc = -TUSHI_EACCES;
    if (rc == 0) {
        for (int i = 0; i < TASK_MAX; i++) {
            task_t *o = task_by_index(i);
            if (!o || !cwd_same_process(t, o))
                continue;
            str_copy(o->cwd, resolved, PATH_MAX);
            o->cwd_inode = (uint32_t)st.inode;
            o->cwd_generation = gen;
            o->cwd_valid = 1;
        }
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int vfs_cwd_base(task_t *t, char *out, int cap)
{
    mutex_lock(&g_fs_mutex);
    if (!t->cwd_valid || !t->cwd[0]) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_ENOENT; /* invalidated: honest, not stale */
    }
    char cwd[PATH_MAX];
    str_copy(cwd, t->cwd, PATH_MAX);
    int i = str_len128(cwd);
    int rc = ancestors_ok(t, cwd);
    tushi_stat_t st;
    uint32_t gen = 0;
    if (rc == 0)
        rc = stat_locked(t, cwd, &st, &gen);
    if (rc == 0 && !st.is_dir)
        rc = -TUSHI_ENOENT;
    if (rc == 0 && t->cwd_inode == 0) {
        /* Default "/" from task_clear: capture identity now. */
        for (int k = 0; k < TASK_MAX; k++) {
            task_t *o = task_by_index(k);
            if (o && cwd_same_process(t, o) && o->cwd_inode == 0) {
                o->cwd_inode = (uint32_t)st.inode;
                o->cwd_generation = gen;
            }
        }
    } else if (rc == 0 &&
               (st.inode != t->cwd_inode ||
                gen != t->cwd_generation)) {
        /* The path now names a different directory (replaced,
         * or removed and recreated): invalidate explicitly.
         * Virtual cwds have stable inodes and generation 0;
         * a dead /proc/<pid> cwd stats ENOENT above. */
        for (int k = 0; k < TASK_MAX; k++) {
            task_t *o = task_by_index(k);
            if (o && cwd_same_process(t, o))
                o->cwd_valid = 0;
        }
        rc = -TUSHI_ENOENT;
    }
    if (rc == 0) {
        if (i + 1 > cap)
            rc = -TUSHI_EINVAL;
        else
            str_copy(out, cwd, cap);
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}
