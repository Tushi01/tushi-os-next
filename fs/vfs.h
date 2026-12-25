/* VFS layer (M4): path resolution + per-process fd table over
 * TushiFS. Syscall-facing functions take user pointers and return
 * negative TUSHI_E* errors. In M3 these return -TUSHI_ENOSYS;
 * M4 wires them to the real filesystem. */
#ifndef TUSHI_FS_VFS_H
#define TUSHI_FS_VFS_H

#include <stdint.h>
#include "sched.h"

int64_t vfs_open(task_t *t, uint64_t user_path, uint64_t flags);
int64_t vfs_read(task_t *t, int fd, uint64_t user_buf, uint64_t len);
int64_t vfs_write(task_t *t, int fd, uint64_t user_buf, uint64_t len);
int64_t vfs_close(task_t *t, int fd);
int64_t vfs_seek(task_t *t, int fd, int64_t offset, int whence);
int64_t vfs_stat(task_t *t, uint64_t user_path, uint64_t user_buf);
int64_t vfs_listdir(task_t *t, uint64_t user_path, uint64_t user_buf,
                    uint64_t len);

/* Mount the root filesystem from the boot disk (M4). Returns 0 when
 * a filesystem is mounted (formatted first if the disk was blank),
 * negative when no disk/filesystem is available. */
int vfs_init(void);
int vfs_mounted(void);
int vfs_read_only(void);
void vfs_close_all(task_t *t);
struct tushifs;
struct tushifs *vfs_root_fs(void);
void vfs_lock(void);
void vfs_unlock(void);

#endif
