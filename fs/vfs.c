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
#include "tushifs.h"
#include "tushi/syscall.h"

#define OPEN_MAX 32
#define PATH_MAX 128

typedef struct {
    int used;
    char path[PATH_MAX];
    uint64_t offset;
    int is_dir;
    uint32_t inode; /* identity check: path must still name it */
} open_file_t;

static virtio_blk_t g_blk;
static tushifs_t g_fs;
static mutex_t g_fs_mutex;
static int g_mounted;
static int g_read_only;
static open_file_t g_open[OPEN_MAX];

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
        if (idx >= 0 && idx < OPEN_MAX)
            g_open[idx].used = 0;
        t->fds[i] = -1;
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

    const pci_device_t *disk = NULL;
    for (int i = 0; i < n && !disk; i++) {
        if (devs[i].vendor == VIRTIO_PCI_VENDOR_ID &&
            devs[i].device == VIRTIO_BLK_DEVICE_ID)
            disk = &devs[i]; /* first disk wins: deterministic */
    }
    if (!disk) {
        klog(LOG_WARN, "vfs", "no virtio-blk disk found");
        return 1;
    }
    int rc = virtio_blk_init(&g_blk, disk, alloc_contig_cb, p2v_cb, NULL);
    if (rc != 0) {
        klog(LOG_ERROR, "vfs", "virtio-blk init failed rc=%d", (int64_t)rc);
        return -TUSHI_EIO;
    }
    klog(LOG_INFO, "vfs", "virtio-blk capacity=%u sectors flush=%u ro=%u",
         g_blk.capacity, (uint64_t)g_blk.has_flush,
         (uint64_t)g_blk.read_only);

    rc = tushifs_mount(&g_fs, &g_blk.dev);
    if (rc == TUSHIFS_ERR_BLANK) {
        klog(LOG_INFO, "vfs", "blank disk: formatting TushiFS");
        rc = tushifs_format(&g_blk.dev);
        if (rc != 0) {
            klog(LOG_ERROR, "vfs", "format failed rc=%d", (int64_t)rc);
            return -TUSHI_EIO;
        }
        rc = tushifs_mount(&g_fs, &g_blk.dev);
    }
    if (rc == TUSHIFS_ERR_CORRUPT) {
        klog(LOG_ERROR, "vfs", "TushiFS corrupt: mount refused");
        return 2;
    }
    if (rc != 0) {
        klog(LOG_ERROR, "vfs", "mount failed rc=%d", (int64_t)rc);
        return -TUSHI_EIO;
    }
    g_mounted = 1;
    g_read_only = g_blk.read_only;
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

static open_file_t *fd_lookup(task_t *t, int fd)
{
    if (fd < 3 || fd >= 3 + TASK_FD_MAX)
        return NULL;
    int idx = t->fds[fd - 3];
    if (idx < 0 || idx >= OPEN_MAX || !g_open[idx].used)
        return NULL;
    return &g_open[idx];
}

int64_t vfs_open(task_t *t, uint64_t user_path, uint64_t flags)
{
    if (!g_mounted)
        return -TUSHI_ENOENT;
    char path[PATH_MAX];
    int rc = copy_path(path, user_path);
    if (rc != 0)
        return rc;
    int slot = -1;
    for (int i = 0; i < TASK_FD_MAX; i++)
        if (t->fds[i] < 0) {
            slot = i;
            break;
        }
    if (slot < 0)
        return -TUSHI_ENOMEM;

    if (g_read_only && (flags & (TUSHI_OPEN_CREATE | TUSHI_OPEN_TRUNC)))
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
    tushifs_stat_t st;
    rc = tushifs_stat(&g_fs, path, &st);
    if (rc == TUSHIFS_ERR_NOENT && (flags & TUSHI_OPEN_CREATE)) {
        rc = tushifs_create(&g_fs, path, 0);
        if (rc == 0)
            rc = tushifs_stat(&g_fs, path, &st);
    }
    if (rc == 0 && (flags & TUSHI_OPEN_TRUNC) && !st.is_dir)
        rc = tushifs_truncate(&g_fs, path, 0);
    if (rc == 0 && (flags & TUSHI_OPEN_TRUNC) && !st.is_dir)
        rc = tushifs_stat(&g_fs, path, &st); /* refresh after trunc */
    if (rc != 0) {
        g_open[idx].used = 0;
        mutex_unlock(&g_fs_mutex);
        return map_err(rc);
    }
    g_open[idx].offset = 0;
    g_open[idx].is_dir = st.is_dir;
    g_open[idx].inode = st.inode;
    for (int i = 0; i < PATH_MAX; i++) {
        g_open[idx].path[i] = path[i];
        if (!path[i])
            break;
    }
    t->fds[slot] = idx;
    mutex_unlock(&g_fs_mutex);
    return slot + 3;
}

/* The fd is path-based; verify the path still names the same inode
 * so unlink+recreate cannot redirect an open fd (finding 8). */
static int fd_identity_ok(open_file_t *of)
{
    tushifs_stat_t st;
    if (tushifs_stat(&g_fs, of->path, &st) != 0)
        return 0;
    return st.inode == of->inode;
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
    of->used = 0;
    t->fds[fd - 3] = -1;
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
    (void)t;
    if (!g_mounted)
        return -TUSHI_ENOENT;
    char path[PATH_MAX];
    int rc = copy_path(path, user_path);
    if (rc != 0)
        return rc;
    mutex_lock(&g_fs_mutex);
    tushifs_stat_t st;
    rc = tushifs_stat(&g_fs, path, &st);
    mutex_unlock(&g_fs_mutex);
    if (rc != 0)
        return map_err(rc);
    tushi_stat_t out;
    out.size = st.size;
    out.inode = st.inode;
    out.is_dir = st.is_dir;
    out.perms = st.perms;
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
    (void)t;
    if (!g_mounted)
        return -TUSHI_ENOENT;
    if (len > TUSHI_SYSCALL_MAX_TRANSFER)
        return -TUSHI_EINVAL;
    char path[PATH_MAX];
    int rc = copy_path(path, user_path);
    if (rc != 0)
        return rc;
    static char buf[8192]; /* under g_fs_mutex */
    uint64_t cap = len < sizeof(buf) ? len : sizeof(buf);
    struct list_ctx lc = {buf, cap, 0};
    mutex_lock(&g_fs_mutex);
    rc = tushifs_list(&g_fs, path, list_cb, &lc);
    mutex_unlock(&g_fs_mutex);
    if (rc != 0 && rc != 1)
        return map_err(rc);
    uint64_t n = lc.len < len ? lc.len : len;
    if (copy_to_user(user_buf, buf, n) != 0)
        return -TUSHI_EFAULT;
    return (int64_t)n;
}
