/* VFS layer (M4/M5): path resolution + per-process fd table over
 * TushiFS. Syscall-facing functions take user pointers and return
 * negative TUSHI_E* errors. Permission bits enforced: owner
 * uid/gid in the inode, uid 0 bypasses, owner/group/other bits,
 * execute on every ancestor directory (M11). */
#ifndef TUSHI_FS_VFS_H
#define TUSHI_FS_VFS_H

#include <stdint.h>
#include "sched.h"
#include "tushi/syscall.h" /* tushi_stat_t */

int64_t vfs_open(task_t *t, uint64_t user_path, uint64_t flags);
int64_t vfs_read(task_t *t, int fd, uint64_t user_buf, uint64_t len);
int64_t vfs_write(task_t *t, int fd, uint64_t user_buf, uint64_t len);
int64_t vfs_close(task_t *t, int fd);
int64_t vfs_seek(task_t *t, int fd, int64_t offset, int whence);
int64_t vfs_stat(task_t *t, uint64_t user_path, uint64_t user_buf);
int64_t vfs_listdir(task_t *t, uint64_t user_path, uint64_t user_buf,
                    uint64_t len);
int64_t vfs_chmod(task_t *t, uint64_t user_path, uint64_t perms);
int64_t vfs_mkdir(task_t *t, uint64_t user_path);
int64_t vfs_unlink(task_t *t, uint64_t user_path);

/* Kernel-internal helpers (exec loader, self-tests). Paths are
 * kernel strings; no permission check (caller enforces). */
int vfs_stat_kernel(const char *path, tushi_stat_t *out);
/* Read a whole file into a kernel buffer. Returns size >= 0 or
 * negative TUSHI_E*; -TUSHI_ENOMEM when the file exceeds cap. */
int64_t vfs_read_file_kernel(const char *path, void *buf, uint64_t cap);
int vfs_chmod_kernel(const char *path, uint32_t perms);
/* Permission check for exec: 1 when uid/gid may execute. */
int vfs_exec_allowed(int uid, int gid, uint32_t perms,
                     uint32_t owner_uid, uint32_t owner_gid);
/* Execute permission on every ancestor directory of path. */
int vfs_ancestors_ok_kernel(const char *path, int uid, int gid);

/* Mount the root filesystem from the boot disk (M4). Returns 0 when
 * a filesystem is mounted (formatted first if the disk was blank),
 * negative when no disk/filesystem is available. */
int vfs_init(void);
int vfs_mounted(void);
/* M9/M10 disk registry: every virtio-blk disk found at vfs_init.
 * Root may be a GPT TushiFS partition (installed) or whole-disk. */
struct blockdev;
int vfs_disk_count(void);
struct blockdev *vfs_disk(int idx);
int vfs_root_disk_index(void);
uint64_t vfs_root_esp_lba(void);     /* 0 = no ESP on root disk */
uint64_t vfs_root_esp_sectors(void);
uint64_t vfs_root_part_lba(void); /* 0 = whole-disk root */
int vfs_read_only(void);
void vfs_close_all(task_t *t);
struct tushifs;
struct tushifs *vfs_root_fs(void);
void vfs_lock(void);
void vfs_unlock(void);

#endif
