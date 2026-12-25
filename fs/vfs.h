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
/* M11 fase 5 fd-object helpers: open files are refcounted so
 * dup/fork share one offset. vfs_fd_ref/unref take the encoded
 * slot value (>= 0). */
void vfs_fd_ref(int idx);
void vfs_fd_unref(int idx);
/* fstat by fd; 0 ok, negative TUSHI_E*. */
int vfs_fstat_fd(task_t *t, int fd, tushi_stat_t *out);
/* Access mode / kind of an open fd: bit0 can_read, bit1
 * can_write, bit2 is_dir, bit3 append. -1 when not a file fd. */
int vfs_fd_info(task_t *t, int fd);
/* pread into a kernel buffer (mmap file-backed, getdents):
 * does not move the fd offset. Returns bytes or negative. */
int64_t vfs_pread_kernel(task_t *t, int fd, void *buf, uint64_t len,
                         uint64_t offset);
/* Linux getdents64 records for a directory fd, using the fd
 * offset as the entry cookie. Writes linux_dirent64 records
 * {u64 ino, i64 off, u16 reclen, u8 type, char name[]} to user
 * memory. Returns bytes written (0 = end) or negative. */
int64_t vfs_getdents64(task_t *t, int fd, uint64_t user_buf,
                       uint64_t len);
/* M12 kernel-path operations (absolute normalized paths) and
 * fd helpers for the Linux layer: cwd/dirfd resolution, rename,
 * truncate, fsync, access with real permission checks. */
int64_t vfs_open_path(task_t *t, const char *path, uint64_t flags,
                      int mode);
int vfs_stat_path(task_t *t, const char *path, tushi_stat_t *out);
int64_t vfs_access_path(task_t *t, const char *path, uint32_t need);
int64_t vfs_mkdir_path(task_t *t, const char *path, int mode);
int64_t vfs_unlink_path(task_t *t, const char *path, int want_dir);
int64_t vfs_rename_path(task_t *t, const char *old_path,
                        const char *new_path);
int64_t vfs_truncate_path(task_t *t, const char *path, uint64_t len);
int64_t vfs_ftruncate(task_t *t, int fd, uint64_t len);
int64_t vfs_fsync(task_t *t, int fd);
int vfs_fd_path(task_t *t, int fd, char *out, int cap);
int vfs_fd_path_any(task_t *t, int fd, char *out, int cap);
int64_t vfs_pwrite_kernel(task_t *t, int fd, const void *buf,
                          uint64_t len, uint64_t offset);
int64_t vfs_chmod_path(task_t *t, const char *path, uint32_t perms);
/* cwd with identity (review M2): vfs_cwd_set validates path is
 * a searchable directory, captures inode+generation and updates
 * every thread of the process under the fs mutex (rename cannot
 * tear the string). vfs_cwd_base copies the cwd out only if it
 * still names the same directory; a replaced, removed or
 * rename-overflowed cwd is -TUSHI_ENOENT, explicitly. */
int vfs_cwd_set(task_t *t, const char *path);
int vfs_cwd_base(task_t *t, char *out, int cap);
int64_t vfs_chown_path(task_t *t, const char *path, int uid, int gid);
struct tushifs;
struct tushifs *vfs_root_fs(void);
void vfs_lock(void);
void vfs_unlock(void);

#endif
