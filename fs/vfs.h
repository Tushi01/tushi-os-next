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
#include "tushifs.h" /* tushifs_time_t */

int64_t vfs_open(task_t *t, uint64_t user_path, uint64_t flags);
/* Open-file operations by pinned index (review M13 H1): the
 * caller holds a reference taken with fd_pin()/vfs_fd_ref(), so
 * the object cannot be freed or aliased by a sibling close.
 * There is deliberately no (task, fd) variant: re-looking-up a
 * slot another thread may have closed and reused is the bug. */
int64_t vfs_read_idx(int idx, uint64_t user_buf, uint64_t len);
int64_t vfs_write_idx(int idx, uint64_t user_buf, uint64_t len);
int64_t vfs_seek_idx(int idx, int64_t offset, int whence);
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
/* Create a directory with explicit owner/mode, no permission
 * check (caller enforces): runtime dirs the kernel owns, e.g.
 * /run/user/<uid> for the Wayland display socket. EEXIST when
 * the path is already there. */
int64_t vfs_mkdir_kernel(const char *path, int mode, int uid,
                         int gid);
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
/* M11 fase 5 fd-object helpers: open files are refcounted so
 * dup/fork share one offset. vfs_fd_ref/unref take the encoded
 * slot value (>= 0). */
void vfs_fd_ref(int idx);
void vfs_fd_unref(int idx);
/* fstat by pinned index; 0 ok, negative TUSHI_E*. */
int vfs_fstat_idx(int idx, tushi_stat_t *out);
/* Access mode / kind of an open file: bit0 can_read, bit1
 * can_write, bit2 is_dir, bit3 append, bit4 /dev/tty,
 * bit5 virtual (/proc or /dev overlay, not a regular file).
 * -1 when not open. */
int vfs_fd_info_idx(int idx);
/* pread into a kernel buffer (mmap file-backed, getdents):
 * does not move the fd offset. Returns bytes or negative. */
int64_t vfs_pread_idx(int idx, void *buf, uint64_t len,
                      uint64_t offset);
/* Linux getdents64 records for a directory fd, using the fd
 * offset as the entry cookie. Writes linux_dirent64 records
 * {u64 ino, i64 off, u16 reclen, u8 type, char name[]} to user
 * memory. Returns bytes written (0 = end) or negative. */
int64_t vfs_getdents64_idx(int idx, uint64_t user_buf,
                           uint64_t len);
/* M12 kernel-path operations (absolute normalized paths) and
 * fd helpers for the Linux layer: cwd/dirfd resolution, rename,
 * truncate, fsync, access with real permission checks. */
/* fd_flags (FD_FLAG_*) are installed atomically with the slot
 * under the per-process fd_mutex (review M13 H1: no post-open
 * flag write on a slot a sibling may have reused). */
int64_t vfs_open_path(task_t *t, const char *path, uint64_t flags,
                      int mode, int fd_flags);
int vfs_stat_path(task_t *t, const char *path, tushi_stat_t *out);
/* stat + inode generation (identity snapshot: inode+generation
 * from one locked lookup, for AF_UNIX bind/connect checks). */
int vfs_stat_identity_path(task_t *t, const char *path,
                           tushi_stat_t *out, uint32_t *gen_out);
/* Canonicalise symlinks (follow_final=0 keeps the final link).
 * out cap must hold the resolved path (<=127 chars + NUL). */
int vfs_resolve_path(task_t *t, const char *path, char *out,
                     int cap, int follow_final);
/* Pure permission test on a stat snapshot (need: 4/2/1 r/w/x). */
int vfs_perm_ok(task_t *t, const tushi_stat_t *st, uint32_t need);
/* lstat: final symlink not followed (M14). */
int vfs_lstat_path(task_t *t, const char *path, tushi_stat_t *out);
/* follow=0 is AT_SYMLINK_NOFOLLOW (M14). */
int64_t vfs_access_path(task_t *t, const char *path, uint32_t need,
                        int follow);
/* Symlinks (M14): create at path (parent resolved, final not),
 * read target into a kernel buffer. readlink returns the full
 * target length or negative TUSHI_E* (EINVAL non-link). */
int64_t vfs_symlink_path(task_t *t, const char *target,
                         const char *path);
int64_t vfs_readlink_path(task_t *t, const char *path, char *buf,
                          int cap);
/* 1 when the pinned open file is /dev/tty (ioctl winsize). */
int vfs_fd_is_tty_idx(int idx);
/* F_SETFL O_NONBLOCK propagation to /dev/tty reads (M14). */
void vfs_fd_set_nonblock_idx(int idx, int on);
int64_t vfs_mkdir_path(task_t *t, const char *path, int mode);
int64_t vfs_unlink_path(task_t *t, const char *path, int want_dir);
int64_t vfs_rename_path(task_t *t, const char *old_path,
                        const char *new_path);
int64_t vfs_truncate_path(task_t *t, const char *path, uint64_t len);
int64_t vfs_ftruncate_idx(int idx, uint64_t len);
int64_t vfs_fsync_idx(int idx);
int vfs_fd_path_idx(int idx, char *out, int cap);
int vfs_fd_path_any_idx(int idx, char *out, int cap);
int64_t vfs_pwrite_idx(int idx, const void *buf, uint64_t len,
                       uint64_t offset);
int64_t vfs_chmod_path(task_t *t, const char *path, uint32_t perms);
/* cwd with identity (review M2): vfs_cwd_set validates path is
 * a searchable directory, captures inode+generation and updates
 * every thread of the process under the fs mutex (rename cannot
 * tear the string). vfs_cwd_base copies the cwd out only if it
 * still names the same directory; a replaced, removed or
 * rename-overflowed cwd is -TUSHI_ENOENT, explicitly. */
int vfs_cwd_set(task_t *t, const char *path);
int vfs_cwd_base(task_t *t, char *out, int cap);
int64_t vfs_chown_path(task_t *t, const char *path, int uid, int gid,
                       int follow);
/* Anchored realtime: RTC seconds at first read plus PIT elapsed
 * since, so CLOCK_REALTIME and filesystem stamps share one
 * monotonic-non-decreasing clock (10 ms grain) and can never
 * step backwards mid-boot the way raw RTC-sec + tick-fraction
 * could. Declared: may drift from the RTC over long uptime;
 * there is no clock_settime to re-anchor it. */
void vfs_realtime_now(int64_t *sec, uint32_t *nsec);
/* utimensat semantics per field: mode 0 = keep stored value
 * (UTIME_OMIT), 1 = set to now (UTIME_NOW / times == NULL),
 * 2 = set the explicit value. Permission rules are Linux's:
 * any explicit field needs owner/root (EPERM), now-only needs
 * write permission or owner (EACCES), both-keep needs neither
 * and changes nothing (ctime included). Virtual paths and a
 * read-only root are EROFS. follow=0 acts on a symlink itself. */
#define VFS_TIME_KEEP 0
#define VFS_TIME_NOW 1
#define VFS_TIME_SET 2
int64_t vfs_utimens_path(task_t *t, const char *path, int follow,
                         int atime_mode,
                         const tushifs_time_t *atime,
                         int mtime_mode,
                         const tushifs_time_t *mtime);
/* futimens by pinned fd index (file or directory). */
int64_t vfs_utimens_idx(task_t *t, int idx,
                        int atime_mode,
                        const tushifs_time_t *atime,
                        int mtime_mode,
                        const tushifs_time_t *mtime);
struct tushifs;
struct tushifs *vfs_root_fs(void);
void vfs_lock(void);
void vfs_unlock(void);

#endif
