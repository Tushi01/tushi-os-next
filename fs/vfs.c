/* VFS layer (M4): PCI scan -> VirtIO block -> TushiFS mount, plus
 * the per-process fd table behind the file syscalls. One root
 * mount, one fs mutex (TushiFS is not thread-safe), open-file table
 * shared with per-task fd slots referencing it. */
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

#define OPEN_MAX 32
#define PATH_MAX 128

typedef struct {
    int used;
    char path[PATH_MAX];
    uint64_t offset;
    int is_dir;
    int can_read;  /* access mode fixed at open (M5) */
    int can_write;
    uint32_t inode; /* identity check: path must still name it */
    uint32_t generation;
    int refs;       /* fd slots referencing this open file (M11) */
    int append;     /* O_APPEND: write seeks to end first */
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

/* Permission bits via cred.h: root bypasses; owner/group/other
 * bits against the inode owner uid/gid (M11). */
static cred_t task_cred(task_t *t)
{
    cred_t c = {t->uid, t->gid, t->caps};
    return c;
}
static int perm_ok(task_t *t, const tushifs_stat_t *st, uint32_t need)
{
    cred_t c = task_cred(t);
    return cred_perm_ok(&c, st->perms, st->owner_uid, st->owner_gid,
                        need);
}

int vfs_exec_allowed(int uid, int gid, uint32_t perms,
                     uint32_t owner_uid, uint32_t owner_gid)
{
    cred_t c = {uid, gid, 0};
    return cred_perm_ok(&c, perms, owner_uid, owner_gid, 1);
}

/* Caller holds g_fs_mutex. Every ancestor directory of path must
 * grant execute (review finding 5). Root bypasses. */
static int ancestors_ok(task_t *t, const char *path)
{
    if (t->uid == 0)
        return 0;
    /* Review: "/" itself is an ancestor of every absolute path;
     * chmod 0700 / must actually close the tree. */
    if (path[0] == '/' && path[1] != '\0') {
        tushifs_stat_t rst;
        if (tushifs_stat(&g_fs, "/", &rst) != 0)
            return -TUSHI_ENOENT;
        if (!perm_ok(t, &rst, 1))
            return -TUSHI_EACCES;
    }
    char prefix[PATH_MAX];
    for (int i = 1; path[i]; i++) {
        if (path[i] != '/')
            continue;
        for (int j = 0; j < i; j++)
            prefix[j] = path[j];
        prefix[i] = '\0';
        tushifs_stat_t st;
        int rc = tushifs_stat(&g_fs, prefix, &st);
        if (rc != 0)
            return map_err(rc);
        if (!st.is_dir)
            return -TUSHI_ENOTDIR;
        if (!perm_ok(t, &st, 1))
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
    fake.uid = uid;
    fake.gid = gid;
    mutex_lock(&g_fs_mutex);
    int rc = ancestors_ok(&fake, path);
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
    tushifs_stat_t st;
    int rc = tushifs_stat(&g_fs, parent, &st);
    if (rc != 0)
        return map_err(rc);
    if (!st.is_dir)
        return -TUSHI_ENOTDIR;
    if (ancestors_ok(t, path) != 0)
        return -TUSHI_EACCES;
    return perm_ok(t, &st, 3) ? 0 : -TUSHI_EACCES;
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

/* Release every open file of a dying task (M4 review finding 3:
 * without this, 32 opens without close exhaust the table). */
void vfs_close_all(task_t *t)
{
    mutex_lock(&g_fs_mutex);
    for (int i = 0; i < TASK_FD_MAX; i++) {
        int idx = t->fds[i];
        if (idx >= 0 && idx < OPEN_MAX && g_open[idx].used) {
            if (--g_open[idx].refs <= 0) {
                g_open[idx].used = 0;
                g_open[idx].refs = 0;
            }
            t->fds[i] = FD_CLOSED;
        }
    }
    mutex_unlock(&g_fs_mutex);
}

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

static open_file_t *fd_lookup(task_t *t, int fd)
{
    if (fd < 0 || fd >= TASK_FD_MAX)
        return NULL;
    int idx = t->fds[fd];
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
    return vfs_open_path(t, path, flags, -1);
}

/* Kernel-path open (M12): path is absolute normalized. mode >= 0
 * is the creation mode, masked by the task umask; -1 keeps the
 * historical default perms. */
int64_t vfs_open_path(task_t *t, const char *path_in, uint64_t flags,
                      int mode)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    char path[PATH_MAX];
    int rc = 0;
    for (int i = 0; i < PATH_MAX; i++) {
        path[i] = path_in[i];
        if (!path[i])
            break;
        if (i == PATH_MAX - 1)
            return -TUSHI_EINVAL;
    }
    int slot = -1;
    int fd_limit = process_fd_limit(t);
    for (int i = 0; i < fd_limit; i++)
        if (t->fds[i] == FD_CLOSED) {
            slot = i;
            break;
        }
    if (slot < 0)
        return -TUSHI_EMFILE;
    if (flags & ~(uint64_t)(TUSHI_OPEN_CREATE | TUSHI_OPEN_TRUNC |
                            TUSHI_OPEN_WRITE_ONLY | TUSHI_OPEN_READ_ONLY |
                            TUSHI_OPEN_APPEND))
        return -TUSHI_EINVAL;
    if ((flags & TUSHI_OPEN_WRITE_ONLY) && (flags & TUSHI_OPEN_READ_ONLY))
        return -TUSHI_EINVAL;
    int can_read = !(flags & TUSHI_OPEN_WRITE_ONLY);
    int can_write = !(flags & TUSHI_OPEN_READ_ONLY);
    if ((flags & TUSHI_OPEN_TRUNC) && !can_write)
        return -TUSHI_EINVAL;

    if (g_read_only && (flags & (TUSHI_OPEN_CREATE | TUSHI_OPEN_TRUNC)))
        return -TUSHI_EROFS;
    if (g_read_only && can_write && (flags & TUSHI_OPEN_WRITE_ONLY))
        return -TUSHI_EROFS;
    mutex_lock(&g_fs_mutex);
    int idx = -1;
    for (int i = 0; i < OPEN_MAX; i++)
        if (!g_open[i].used) {
            idx = i;
            g_open[i].used = 1; /* reserve before any mutation */
            break;
        }
    if (idx < 0) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_ENOMEM;
    }
    rc = ancestors_ok(t, path);
    if (rc != 0) {
        g_open[idx].used = 0;
        g_open[idx].refs = 0;
        mutex_unlock(&g_fs_mutex);
        return rc;
    }
    tushifs_stat_t st;
    int just_created = 0;
    rc = tushifs_stat(&g_fs, path, &st);
    if (rc == TUSHIFS_ERR_NOENT && (flags & TUSHI_OPEN_CREATE)) {
        just_created = 1;
        int prc = parent_write_ok(t, path);
        if (prc != 0) {
            g_open[idx].used = 0;
            g_open[idx].refs = 0;
            mutex_unlock(&g_fs_mutex);
            return prc; /* already a negative TUSHI_E* */
        }
        rc = tushifs_create_owner_gid(&g_fs, path, 0, (uint32_t)t->uid,
                                 (uint32_t)t->gid);
        if (rc == 0 && mode >= 0)
            rc = tushifs_chmod(&g_fs, path,
                               (uint16_t)(mode & ~t->umask & 0777));
        if (rc == 0)
            rc = tushifs_stat(&g_fs, path, &st);
    }
    /* Linux: a just-created file is opened without the inode
     * permission check (mode 0 + O_CREAT|O_WRONLY succeeds). */
    if (rc == 0 && !st.is_dir && !just_created) {
        uint32_t need = (can_read ? 4u : 0u) | (can_write ? 2u : 0u);
        if (!perm_ok(t, &st, need)) {
            g_open[idx].used = 0;
            g_open[idx].refs = 0;
            mutex_unlock(&g_fs_mutex);
            return -TUSHI_EACCES;
        }
    }
    if (rc == 0 && st.is_dir && can_write &&
        (flags & TUSHI_OPEN_WRITE_ONLY)) {
        g_open[idx].used = 0;
        g_open[idx].refs = 0;
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EISDIR;
    }
    if (rc == 0 && (flags & TUSHI_OPEN_TRUNC) && !st.is_dir)
        rc = tushifs_truncate(&g_fs, path, 0);
    if (rc == 0 && (flags & TUSHI_OPEN_TRUNC) && !st.is_dir)
        rc = tushifs_stat(&g_fs, path, &st); /* refresh after trunc */
    if (rc != 0) {
        g_open[idx].used = 0;
        g_open[idx].refs = 0;
        mutex_unlock(&g_fs_mutex);
        return map_err(rc);
    }
    g_open[idx].offset = 0;
    g_open[idx].is_dir = st.is_dir;
    g_open[idx].can_read = can_read;
    g_open[idx].can_write = can_write;
    g_open[idx].inode = st.inode;
    g_open[idx].generation = st.generation;
    g_open[idx].append = (flags & TUSHI_OPEN_APPEND) != 0;
    if (g_open[idx].append && !st.is_dir) {
        tushifs_stat_t st2;
        if (tushifs_stat(&g_fs, path, &st2) == 0)
            g_open[idx].offset = st2.size;
    }
    for (int i = 0; i < PATH_MAX; i++) {
        g_open[idx].path[i] = path[i];
        if (!path[i])
            break;
    }
    t->fds[slot] = idx;
    t->fd_flags[slot] = 0;
    mutex_unlock(&g_fs_mutex);
    return slot;
}

/* The fd is path-based; verify the path still names the same inode
 * so unlink+recreate cannot redirect an open fd (finding 8). */
static int fd_identity_ok(open_file_t *of)
{
    tushifs_stat_t st;
    if (tushifs_stat(&g_fs, of->path, &st) != 0)
        return 0;
    return st.inode == of->inode && st.generation == of->generation;
}

int64_t vfs_read(task_t *t, int fd, uint64_t user_buf, uint64_t len)
{
    if (len > TUSHI_SYSCALL_MAX_TRANSFER)
        return -TUSHI_EINVAL;
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup(t, fd);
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

int64_t vfs_write(task_t *t, int fd, uint64_t user_buf, uint64_t len)
{
    if (len > TUSHI_SYSCALL_MAX_TRANSFER)
        return -TUSHI_EINVAL;
    if (g_read_only)
        return -TUSHI_EROFS;
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup(t, fd);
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

int64_t vfs_close(task_t *t, int fd)
{
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup(t, fd);
    if (!of) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    if (--of->refs <= 0) {
        of->used = 0;
        of->refs = 0;
    }
    t->fds[fd] = FD_CLOSED;
    t->fd_flags[fd] = 0;
    mutex_unlock(&g_fs_mutex);
    return 0;
}

int64_t vfs_seek(task_t *t, int fd, int64_t offset, int whence)
{
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup(t, fd);
    if (!of) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    int64_t base;
    if (whence == TUSHI_SEEK_SET) {
        base = 0;
    } else if (whence == TUSHI_SEEK_CUR) {
        base = (int64_t)of->offset;
    } else if (whence == TUSHI_SEEK_END) {
        tushifs_stat_t st;
        int rc = tushifs_stat(&g_fs, of->path, &st);
        if (rc != 0) {
            mutex_unlock(&g_fs_mutex);
            return map_err(rc);
        }
        base = (int64_t)st.size;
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

int64_t vfs_stat(task_t *t, uint64_t user_path, uint64_t user_buf)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    char path[PATH_MAX];
    int rc = resolve_user_path(t, user_path, path);
    if (rc != 0)
        return rc;
    mutex_lock(&g_fs_mutex);
    rc = ancestors_ok(t, path);
    tushifs_stat_t st;
    if (rc == 0) {
        int trc = tushifs_stat(&g_fs, path, &st);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    mutex_unlock(&g_fs_mutex);
    if (rc != 0)
        return rc;
    tushi_stat_t out;
    out.size = st.size;
    out.inode = st.inode;
    out.is_dir = st.is_dir;
    out.perms = st.perms;
    out.owner_uid = st.owner_uid;
    out.owner_gid = st.owner_gid;
    if (copy_to_user(user_buf, &out, sizeof(out)) != 0)
        return -TUSHI_EFAULT;
    return 0;
}

struct list_ctx {
    char *buf;
    uint64_t cap;
    uint64_t len;
};

static int list_cb(void *ctx, const char *name, int is_dir, uint64_t size)
{
    (void)size;
    struct list_ctx *lc = ctx;
    uint64_t n = kstrlen(name);
    if (lc->len + n + 2 > lc->cap)
        return 1; /* stop: buffer full */
    for (uint64_t i = 0; i < n; i++)
        lc->buf[lc->len++] = name[i];
    if (is_dir)
        lc->buf[lc->len++] = '/';
    lc->buf[lc->len++] = '\n';
    return 0;
}

int64_t vfs_listdir(task_t *t, uint64_t user_path, uint64_t user_buf,
                    uint64_t len)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    if (len > TUSHI_SYSCALL_MAX_TRANSFER)
        return -TUSHI_EINVAL;
    char path[PATH_MAX];
    int rc = resolve_user_path(t, user_path, path);
    if (rc != 0)
        return rc;
    char buf[4096]; /* per-call: no cross-process race */
    uint64_t cap = len < sizeof(buf) ? len : sizeof(buf);
    struct list_ctx lc = {buf, cap, 0};
    mutex_lock(&g_fs_mutex);
    rc = ancestors_ok(t, path);
    if (rc != 0) {
        mutex_unlock(&g_fs_mutex);
        return rc;
    }
    {
        tushifs_stat_t st;
        rc = tushifs_stat(&g_fs, path, &st);
        if (rc == 0 && !st.is_dir)
            rc = TUSHIFS_ERR_NOTDIR;
        if (rc == 0 && !perm_ok(t, &st, 5)) { /* r+x */
            mutex_unlock(&g_fs_mutex);
            return -TUSHI_EACCES;
        }
    }
    if (rc == 0)
        rc = tushifs_list(&g_fs, path, list_cb, &lc);
    mutex_unlock(&g_fs_mutex);
    if (rc != 0 && rc != 1)
        return map_err(rc);
    uint64_t n = lc.len < len ? lc.len : len;
    if (copy_to_user(user_buf, buf, n) != 0)
        return -TUSHI_EFAULT;
    return (int64_t)n;
}

/* ---------------- M5: chmod/mkdir/unlink + kernel helpers -------- */

int64_t vfs_chmod(task_t *t, uint64_t user_path, uint64_t perms)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    if (g_read_only)
        return -TUSHI_EROFS;
    char path[PATH_MAX];
    int rc = resolve_user_path(t, user_path, path);
    if (rc != 0)
        return rc;
    mutex_lock(&g_fs_mutex);
    rc = ancestors_ok(t, path);
    if (rc != 0) {
        mutex_unlock(&g_fs_mutex);
        return rc;
    }
    {
        tushifs_stat_t st;
        rc = ancestors_ok(t, path);
        if (rc == 0) {
            int trc = tushifs_stat(&g_fs, path, &st);
            if (trc != 0)
                rc = map_err(trc);
            else if (t->uid != 0 && (uint32_t)t->uid != st.owner_uid)
                rc = -TUSHI_EPERM; /* owner or root only */
        }
    }
    if (rc == 0) {
        int trc = tushifs_chmod(&g_fs, path, (uint16_t)(perms & 0777u));
        rc = trc == 0 ? 0 : map_err(trc);
    }
    mutex_unlock(&g_fs_mutex);
    return rc == 0 ? 0 : map_err(rc);
}

int64_t vfs_mkdir(task_t *t, uint64_t user_path)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    if (g_read_only)
        return -TUSHI_EROFS;
    char path[PATH_MAX];
    int rc = resolve_user_path(t, user_path, path);
    if (rc != 0)
        return rc;
    mutex_lock(&g_fs_mutex);
    rc = parent_write_ok(t, path);
    if (rc == 0) {
        int trc = tushifs_create_owner_gid(&g_fs, path, 1, (uint32_t)t->uid,
                                 (uint32_t)t->gid);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int64_t vfs_unlink(task_t *t, uint64_t user_path)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    if (g_read_only)
        return -TUSHI_EROFS;
    char path[PATH_MAX];
    int rc = resolve_user_path(t, user_path, path);
    if (rc != 0)
        return rc;
    mutex_lock(&g_fs_mutex);
    rc = parent_write_ok(t, path);
    if (rc == 0) {
        int trc = tushifs_unlink(&g_fs, path);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int vfs_stat_kernel(const char *path, tushi_stat_t *out)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    mutex_lock(&g_fs_mutex);
    tushifs_stat_t st;
    int rc = tushifs_stat(&g_fs, path, &st);
    mutex_unlock(&g_fs_mutex);
    if (rc != 0)
        return map_err(rc);
    out->size = st.size;
    out->inode = st.inode;
    out->is_dir = st.is_dir;
    out->perms = st.perms;
    out->owner_uid = st.owner_uid;
    out->owner_gid = st.owner_gid;
    return 0;
}

int64_t vfs_read_file_kernel(const char *path, void *buf, uint64_t cap)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    mutex_lock(&g_fs_mutex);
    tushifs_stat_t st;
    int rc = tushifs_stat(&g_fs, path, &st);
    if (rc != 0) {
        mutex_unlock(&g_fs_mutex);
        return map_err(rc);
    }
    if (st.is_dir) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EISDIR;
    }
    if (st.size > cap) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_ENOMEM;
    }
    uint64_t got = 0;
    rc = tushifs_read(&g_fs, path, 0, buf, st.size, &got);
    mutex_unlock(&g_fs_mutex);
    if (rc != 0)
        return map_err(rc);
    if (got != st.size)
        return -TUSHI_EIO;
    return (int64_t)got;
}

int vfs_chmod_kernel(const char *path, uint32_t perms)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    if (g_read_only)
        return -TUSHI_EROFS;
    mutex_lock(&g_fs_mutex);
    int rc = tushifs_chmod(&g_fs, path, (uint16_t)(perms & 0777u));
    mutex_unlock(&g_fs_mutex);
    return rc == 0 ? 0 : map_err(rc);
}

/* ---------------- M11 fase 5: fd helpers ---------------- */

int vfs_fstat_fd(task_t *t, int fd, tushi_stat_t *out)
{
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup(t, fd);
    if (!of) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    tushifs_stat_t st;
    int rc = tushifs_stat(&g_fs, of->path, &st);
    mutex_unlock(&g_fs_mutex);
    if (rc != 0)
        return map_err(rc);
    out->size = st.size;
    out->inode = st.inode;
    out->is_dir = st.is_dir;
    out->perms = st.perms;
    out->owner_uid = st.owner_uid;
    out->owner_gid = st.owner_gid;
    return 0;
}

int vfs_fd_info(task_t *t, int fd)
{
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup(t, fd);
    int info = -1;
    if (of)
        info = (of->can_read ? 1 : 0) | (of->can_write ? 2 : 0) |
               (of->is_dir ? 4 : 0) | (of->append ? 8 : 0);
    mutex_unlock(&g_fs_mutex);
    return info;
}

int64_t vfs_pread_kernel(task_t *t, int fd, void *buf, uint64_t len,
                         uint64_t offset)
{
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup(t, fd);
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
    uint8_t is_dir[64];
    int count;
    int overflow;
};
static int dent_cb(void *ctx, const char *name, int is_dir, uint64_t size)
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
    dc->is_dir[i] = (uint8_t)is_dir;
    return 0;
}

int64_t vfs_getdents64(task_t *t, int fd, uint64_t user_buf, uint64_t len)
{
    if (len < 32)
        return -TUSHI_EINVAL;
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup(t, fd);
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
    struct dent_ctx dc; /* stack: entries are copied to user
                           after g_fs_mutex is dropped, a static
                           here raced with the next getdents */
    dc.count = 0;
    dc.overflow = 0;
    char path[PATH_MAX];
    for (int i = 0; i < PATH_MAX; i++) {
        path[i] = of->path[i];
        if (!path[i])
            break;
    }
    uint64_t cookie = of->offset;
    int rc = tushifs_list(&g_fs, path, dent_cb, &dc);
    mutex_unlock(&g_fs_mutex);
    if (rc != 0 && rc != 1)
        return map_err(rc);
    uint64_t done = 0;
    uint64_t idx = cookie;
    while (idx < (uint64_t)dc.count) {
        const char *name = dc.names[idx];
        uint64_t nlen = kstrlen(name);
        uint64_t reclen = (19 + nlen + 1 + 7) & ~7ULL;
        if (done + reclen > len)
            break;
        uint8_t rec[96];
        memset(rec, 0, sizeof(rec));
        uint64_t ino = idx + 2; /* stable within one listing */
        int64_t off = (int64_t)(idx + 1);
        uint16_t rl = (uint16_t)reclen;
        memcpy(rec + 0, &ino, 8);
        memcpy(rec + 8, &off, 8);
        memcpy(rec + 16, &rl, 2);
        rec[18] = dc.is_dir[idx] ? 4 : 8; /* DT_DIR / DT_REG */
        memcpy(rec + 19, name, (size_t)nlen + 1);
        if (copy_to_user(user_buf + done, rec, reclen) != 0)
            return done ? (int64_t)done : -TUSHI_EFAULT;
        done += reclen;
        idx++;
    }
    if (done == 0 && idx < (uint64_t)dc.count)
        return -TUSHI_EINVAL; /* buffer too small for one record */
    mutex_lock(&g_fs_mutex);
    of = fd_lookup(t, fd);
    if (of)
        of->offset = idx;
    mutex_unlock(&g_fs_mutex);
    return (int64_t)done;
}

/* ---------------- M12: kernel-path operations ----------------
 * Paths are absolute normalized (resolve_user_path / dirfd join
 * in the syscall layer). Permission rules match the user-path
 * entry points: ancestors execute, parent write+execute for
 * create/unlink/rename, owner bits for access/truncate. */

int vfs_stat_path(task_t *t, const char *path, tushi_stat_t *out)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    mutex_lock(&g_fs_mutex);
    int rc = ancestors_ok(t, path);
    tushifs_stat_t st;
    if (rc == 0) {
        int trc = tushifs_stat(&g_fs, path, &st);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    mutex_unlock(&g_fs_mutex);
    if (rc != 0)
        return rc;
    out->size = st.size;
    out->inode = st.inode;
    out->is_dir = st.is_dir;
    out->perms = st.perms;
    out->owner_uid = st.owner_uid;
    out->owner_gid = st.owner_gid;
    return 0;
}

int64_t vfs_access_path(task_t *t, const char *path, uint32_t need)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    mutex_lock(&g_fs_mutex);
    int rc = ancestors_ok(t, path);
    tushifs_stat_t st;
    if (rc == 0) {
        int trc = tushifs_stat(&g_fs, path, &st);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    if (rc == 0 && need && !perm_ok(t, &st, need))
        rc = -TUSHI_EACCES;
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int64_t vfs_mkdir_path(task_t *t, const char *path, int mode)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    if (g_read_only)
        return -TUSHI_EROFS;
    mutex_lock(&g_fs_mutex);
    int rc = parent_write_ok(t, path);
    if (rc == 0) {
        int trc = tushifs_create_owner_gid(&g_fs, path, 1,
                                           (uint32_t)t->uid,
                                           (uint32_t)t->gid);
        rc = trc == 0 ? 0 : map_err(trc);
        if (rc == 0 && mode >= 0) {
            trc = tushifs_chmod(&g_fs, path,
                                (uint16_t)(mode & ~t->umask & 0777));
            rc = trc == 0 ? 0 : map_err(trc);
        }
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}

/* want_dir: 1 = rmdir semantics (target must be a directory),
 * 0 = unlink semantics (directory target is EISDIR), -1 = legacy
 * native behaviour (either). */
int64_t vfs_unlink_path(task_t *t, const char *path, int want_dir)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    if (g_read_only)
        return -TUSHI_EROFS;
    mutex_lock(&g_fs_mutex);
    int rc = parent_write_ok(t, path);
    tushifs_stat_t st;
    if (rc == 0) {
        int trc = tushifs_stat(&g_fs, path, &st);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    if (rc == 0 && want_dir == 1 && !st.is_dir)
        rc = -TUSHI_ENOTDIR;
    if (rc == 0 && want_dir == 0 && st.is_dir)
        rc = -TUSHI_EISDIR;
    if (rc == 0) {
        int trc = tushifs_unlink(&g_fs, path);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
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
    if (!g_mounted)
        return -TUSHI_ENOENT;
    if (g_read_only)
        return -TUSHI_EROFS;
    mutex_lock(&g_fs_mutex);
    int rc = parent_write_ok(t, old_path);
    if (rc == 0)
        rc = parent_write_ok(t, new_path);
    if (rc == 0) {
        int trc = tushifs_rename(&g_fs, old_path, new_path);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    if (rc == 0) {
        for (int i = 0; i < OPEN_MAX; i++)
            if (g_open[i].used)
                rename_rewrite(g_open[i].path, old_path, new_path);
        for (int i = 0; i < TASK_MAX; i++) {
            task_t *o = task_by_index(i);
            if (o && o->cwd[0] &&
                !rename_rewrite(o->cwd, old_path, new_path))
                o->cwd_valid = 0; /* explicit, under fs mutex:
                                     no torn/stale cwd string */ 
        }
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int64_t vfs_truncate_path(task_t *t, const char *path, uint64_t len)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    if (g_read_only)
        return -TUSHI_EROFS;
    mutex_lock(&g_fs_mutex);
    int rc = ancestors_ok(t, path);
    tushifs_stat_t st;
    if (rc == 0) {
        int trc = tushifs_stat(&g_fs, path, &st);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    if (rc == 0 && st.is_dir)
        rc = -TUSHI_EISDIR;
    if (rc == 0 && !perm_ok(t, &st, 2))
        rc = -TUSHI_EACCES;
    if (rc == 0) {
        int trc = tushifs_truncate(&g_fs, path, len);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int64_t vfs_ftruncate(task_t *t, int fd, uint64_t len)
{
    if (g_read_only)
        return -TUSHI_EROFS;
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup(t, fd);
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
    if (!fd_identity_ok(of)) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    int trc = tushifs_truncate(&g_fs, of->path, len);
    mutex_unlock(&g_fs_mutex);
    return trc == 0 ? 0 : map_err(trc);
}

/* fsync/fdatasync on a file fd: mutations already flush, this
 * flushes the device cache again and reports real errors. */
int64_t vfs_fsync(task_t *t, int fd)
{
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup(t, fd);
    if (!of) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_EBADF;
    }
    int trc = tushifs_sync(&g_fs);
    mutex_unlock(&g_fs_mutex);
    return trc == 0 ? 0 : map_err(trc);
}

/* Path of an open directory fd (dirfd base, M12). The open file
 * is path-based with identity checks, so the stored path is the
 * directory the fd names; a renamed directory keeps resolving
 * through its new name only if the caller reopens it (declared:
 * dirfd follows the path captured at open, identity-checked on
 * use through the resolved path's ancestors). */
static int fd_path_common(task_t *t, int fd, char *out, int cap,
                          int want_dir)
{
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup(t, fd);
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

/* pwrite without moving the fd offset (M12: fixes the declared
 * seek+write pwrite64). Kernel buffer in, bytes out. */
int64_t vfs_pwrite_kernel(task_t *t, int fd, const void *buf,
                          uint64_t len, uint64_t offset)
{
    if (g_read_only)
        return -TUSHI_EROFS;
    mutex_lock(&g_fs_mutex);
    open_file_t *of = fd_lookup(t, fd);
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
    if (!g_mounted)
        return -TUSHI_ENOENT;
    if (g_read_only)
        return -TUSHI_EROFS;
    mutex_lock(&g_fs_mutex);
    int rc = ancestors_ok(t, path);
    tushifs_stat_t st;
    if (rc == 0) {
        int trc = tushifs_stat(&g_fs, path, &st);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    if (rc == 0 && t->uid != 0 && (uint32_t)t->uid != st.owner_uid)
        rc = -TUSHI_EPERM;
    if (rc == 0) {
        int trc = tushifs_chmod(&g_fs, path, (uint16_t)(perms & 0777u));
        rc = trc == 0 ? 0 : map_err(trc);
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int64_t vfs_chown_path(task_t *t, const char *path, int uid, int gid)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    if (g_read_only)
        return -TUSHI_EROFS;
    if (t->uid != 0)
        return -TUSHI_EPERM; /* no chown privilege for users */
    mutex_lock(&g_fs_mutex);
    int rc = ancestors_ok(t, path);
    tushifs_stat_t st;
    if (rc == 0) {
        int trc = tushifs_stat(&g_fs, path, &st);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    if (rc == 0) {
        int trc = tushifs_chown(&g_fs, path,
                                uid < 0 ? st.owner_uid : (uint32_t)uid,
                                gid < 0 ? st.owner_gid : (uint32_t)gid);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int vfs_fd_path(task_t *t, int fd, char *out, int cap)
{
    return fd_path_common(t, fd, out, cap, 1);
}
int vfs_fd_path_any(task_t *t, int fd, char *out, int cap)
{
    return fd_path_common(t, fd, out, cap, 0);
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
    if (!g_mounted)
        return -TUSHI_ENOENT;
    mutex_lock(&g_fs_mutex);
    int rc = ancestors_ok(t, path);
    tushifs_stat_t st;
    if (rc == 0) {
        int trc = tushifs_stat(&g_fs, path, &st);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    if (rc == 0 && !st.is_dir)
        rc = -TUSHI_ENOTDIR;
    if (rc == 0 && !perm_ok(t, &st, 1))
        rc = -TUSHI_EACCES;
    if (rc == 0) {
        /* Share with every thread of the process (CLONE_FS
         * semantics): a chdir from any thread moves them all. */
        for (int i = 0; i < TASK_MAX; i++) {
            task_t *o = task_by_index(i);
            if (!o || !cwd_same_process(t, o))
                continue;
            int j = 0;
            while (path[j] && j < PATH_MAX - 1) {
                o->cwd[j] = path[j];
                j++;
            }
            o->cwd[j] = '\0';
            o->cwd_inode = st.inode;
            o->cwd_generation = st.generation;
            o->cwd_valid = 1;
        }
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}

int vfs_cwd_base(task_t *t, char *out, int cap)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    mutex_lock(&g_fs_mutex);
    if (!t->cwd_valid || !t->cwd[0]) {
        mutex_unlock(&g_fs_mutex);
        return -TUSHI_ENOENT; /* invalidated: honest, not stale */
    }
    char cwd[PATH_MAX];
    int i = 0;
    while (t->cwd[i] && i < PATH_MAX - 1) {
        cwd[i] = t->cwd[i];
        i++;
    }
    cwd[i] = '\0';
    int rc = ancestors_ok(t, cwd);
    tushifs_stat_t st;
    if (rc == 0) {
        int trc = tushifs_stat(&g_fs, cwd, &st);
        rc = trc == 0 ? 0 : map_err(trc);
    }
    if (rc == 0 && !st.is_dir)
        rc = -TUSHI_ENOENT;
    if (rc == 0 && t->cwd_inode == 0) {
        /* Default "/" from task_clear: capture identity now. */
        for (int k = 0; k < TASK_MAX; k++) {
            task_t *o = task_by_index(k);
            if (o && cwd_same_process(t, o) && o->cwd_inode == 0) {
                o->cwd_inode = st.inode;
                o->cwd_generation = st.generation;
            }
        }
    } else if (rc == 0 &&
               (st.inode != t->cwd_inode ||
                st.generation != t->cwd_generation)) {
        /* The path now names a different directory (replaced,
         * or removed and recreated): invalidate explicitly. */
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
        else {
            for (int j = 0; j <= i; j++)
                out[j] = cwd[j];
        }
    }
    mutex_unlock(&g_fs_mutex);
    return rc;
}
