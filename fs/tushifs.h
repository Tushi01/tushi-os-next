/* TushiFS v1 — native filesystem for Tushi OS NEXT (M4).
 *
 * Pure module: no libc, no malloc. Only <stdint.h>/<stddef.h> plus the
 * block-device interface from "block.h" (drivers/block.h in the kernel
 * build; include path must cover both fs/ and drivers/). All buffers are
 * static members of tushifs_t, so one mounted filesystem costs ~12 KiB
 * of caller-provided storage and nothing on the heap.
 *
 * Threading: NOT thread-safe and NOT reentrant. The kernel must
 * serialize every call on a given tushifs_t (e.g. one mutex per mount).
 * The list callback must not call back into this API.
 *
 * ---------------------------------------------------------------------
 * On-disk format v1 (all integers little-endian, block = 4096 bytes =
 * 8 x 512-byte sectors):
 *
 *   block 0                  superblock
 *   bitmap_start ..          data-block bitmap, 1 bit per data block
 *                            (bit i = block data_start + i; 1 = used;
 *                            tail bits past data_blocks are set to 1)
 *   inode_start ..           inode table, 128-byte inodes
 *   data_start ..            data blocks (files and directories)
 *
 * Superblock (block 0; fields at these byte offsets, rest zero):
 *    0  char     magic[8]      "TUSHIFS1"
 *    8  uint32_t version       1
 *   12  uint32_t block_size    4096
 *   16  uint32_t total_blocks  whole device, in 4096-byte blocks
 *   20  uint32_t bitmap_start  always 1
 *   24  uint32_t bitmap_blocks
 *   28  uint32_t inode_start   1 + bitmap_blocks
 *   32  uint32_t inode_blocks
 *   36  uint32_t inode_count
 *   40  uint32_t data_start    inode_start + inode_blocks
 *   44  uint32_t data_blocks   total_blocks - data_start
 *   48  uint32_t root_inode    always 1 (inode 0 is the null inode)
 *   52  uint32_t free_blocks   advisory; mount recounts the bitmap
 *   56  uint32_t checksum      CRC32 of the whole 4096-byte block with
 *                              this field zeroed
 *
 * Inode (128 bytes):
 *    0  uint8_t  type          0 = free, 1 = file, 2 = directory,
 *                               3 = symlink (M14)
 *    1  uint8_t  flags         reserved, zero
 *    2  uint16_t perms         POSIX-style mode bits (0644 / 0755)
 *    4  uint32_t reserved0     zero
 *    8  uint64_t size          bytes (directories: multiple of 64)
 *   16  uint32_t direct[12]    data block numbers, 0 = hole
 *   64  uint32_t indirect      block of 1024 uint32_t block numbers,
 *                              0 = none; entries 0 = hole
 *   68  uint32_t checksum      CRC32 of the 128 bytes with this field
 *                              zeroed; verified on every inode read,
 *                              including free inodes (a free inode is
 *                              all-zero plus a valid checksum)
 *   72  uint32_t owner_uid     (M5; was reserved, old images = root)
 *   76  uint32_t generation    bumped on unlink (fd identity)
 *   80  uint32_t owner_gid     (M11; was reserved, old images = 0)
 *   84  uint32_t atime_nsec    (timestamps: was reserved, so old
 *   88  int64_t  atime_sec      images read as epoch 1970-01-01 and
 *   96  uint32_t mtime_nsec     gain real times on first mutation;
 *  100  uint32_t reserved_ts0   no format version bump, no migration
 *  104  int64_t  mtime_sec      step. nsec must be < 1e9 or the
 *  112  uint32_t ctime_nsec     inode is CORRUPT, checksum or not)
 *  116  uint32_t reserved_ts1
 *  120  int64_t  ctime_sec
 * Max file size is therefore (12 + 1024) * 4096 = 4,243,456 bytes.
 * There is no double-indirect block in v1.
 *
 * Directory: a file whose content is 64-byte dirents; no "." or ".."
 * entries are stored. A dirent with inode == 0 is a free slot and is
 * reused before the directory grows. Directories never shrink.
 *   dirent: 0 uint32_t inode; 4 uint8_t type (1 file, 2 dir,
 *           3 symlink: content is the target path, perms 0777,
 *           size = target length; following is the VFS layer's
 *           job, this layer never follows, M14);
 *           5 uint8_t name_len (1..48); 6 char name[50] (not
 *           NUL-terminated on disk); 56 uint8_t pad[8] zero.
 *
 * Geometry (from device size, computed by tushifs_format and enforced
 * exactly by tushifs_mount):
 *   total_blocks  = sector_count / 8, supported range 256..65536
 *                   blocks (1 MiB .. 256 MiB); format rejects devices
 *                   outside it with TUSHIFS_ERR_INVAL.
 *   inode_count   = clamp(total_blocks / 4, 64, 4096)
 *                   (one inode per 16 KiB of device, capped).
 *   inode_blocks  = inode_count * 128 / 4096
 *   bitmap_blocks = ceil(data_blocks / 32768), solved together with
 *                   data_start = 1 + bitmap_blocks + inode_blocks and
 *                   data_blocks = total_blocks - data_start.
 *
 * Crash consistency (basic write ORDERING only, NO journaling, and
 * no flush/barrier between the ordered steps: the ordering below is
 * only honoured by devices that preserve write order or are
 * write-through. On a writeback-cache device a power loss can
 * persist the steps in any order; durability is only guaranteed
 * for operations that completed (final superblock + flush). The
 * mount-time fsck-lite refuses filesystems whose bitmap/inode
 * references are inconsistent rather than corrupting further.
 * A crash can leak blocks/inodes and lose the last operation):
 *   - a block's bitmap bit is written before any inode references it;
 *   - new data/indirect blocks are zeroed before being referenced;
 *   - file data is written before the inode that exposes it (size);
 *   - a new inode is written before the dirent that names it;
 *   - unlink removes the dirent first, then frees the inode, then
 *     clears bitmap bits; truncate writes the shrunk inode (and the
 *     pruned indirect block) before clearing bitmap bits, so a block
 *     is never both free in the bitmap and referenced by an inode;
 *   - format zeroes the superblock first and writes it last, so an
 *     interrupted format mounts as BLANK, never as a half-filesystem;
 *   - the superblock free_blocks count is rewritten at the end of
 *     each mutating operation and dev->flush (if non-NULL) is called
 *     after it. Mount recounts the bitmap and trusts the recount over
 *     the stored count.
 * Limits: no journaling, no fsync granularity below whole-operation
 * flush, no hard links, no birth time, owner uid/gid + perms
 * stored (enforced by the VFS layer, not here), one indirect level, names <= 48 bytes.
 * Timestamps: atime/mtime/ctime are real when the caller installs
 * a clock with tushifs_set_clock (the kernel does, from its
 * anchored realtime; mkimage does, from the host). Without a
 * clock, stamps are no-ops and times stay as stored (epoch on a
 * fresh/old image) -- explicit tushifs_set_times still works.
 * Create stamps a/m/c and the parent dir m/c; write/truncate
 * stamp m/c; chmod/chown/rename stamp c (rename also both
 * parents' m/c); unlink stamps the parent m/c; read/list stamp
 * atime relatime-style (only when atime <= mtime, atime <= ctime
 * or atime is over 24 h old), best-effort. ctime can never be
 * set directly, only moved to now by a metadata change.
 * Rename has no journal either: its crash windows are declared
 * at tushifs_rename below (leaked inode / both names, never a
 * lost source or a destination unlinked before its replacement
 * is in place). Corruption is detected (checksums, range checks) and
 * reported as TUSHIFS_ERR_CORRUPT; it is not repaired beyond the
 * free-block recount.
 *
 * Paths: absolute only ("/a/b/c"), "/" is the root directory.
 * Components are 1..48 bytes, may not be "." or ".." (rejected with
 * TUSHIFS_ERR_INVAL, not resolved), may not contain control bytes
 * (< 0x20 or 0x7f). Empty components ("//", trailing "/") are
 * rejected with TUSHIFS_ERR_INVAL.
 *
 * Errors: every function returns 0 on success or one of the negative
 * TUSHIFS_ERR_* codes below.
 */
#ifndef TUSHI_FS_TUSHIFS_H
#define TUSHI_FS_TUSHIFS_H

#include <stdint.h>
#include <stddef.h>
#include "block.h"

#define TUSHIFS_BLOCK_SIZE   4096u
#define TUSHIFS_NAME_MAX     48u
#define TUSHIFS_DIRECT       12u
#define TUSHIFS_INDIRECT     1024u
#define TUSHIFS_MAX_FILE     ((uint64_t)(TUSHIFS_DIRECT + TUSHIFS_INDIRECT) \
                              * TUSHIFS_BLOCK_SIZE)

#define TUSHIFS_ERR_INVAL       (-1)
#define TUSHIFS_ERR_NOENT       (-2)
#define TUSHIFS_ERR_EXIST       (-3)
#define TUSHIFS_ERR_NOSPC       (-4)
#define TUSHIFS_ERR_NOTDIR      (-5)
#define TUSHIFS_ERR_ISDIR       (-6)
#define TUSHIFS_ERR_NOTEMPTY    (-7)
#define TUSHIFS_ERR_BLANK       (-8)
#define TUSHIFS_ERR_CORRUPT     (-9)
#define TUSHIFS_ERR_IO          (-10)
#define TUSHIFS_ERR_NAMETOOLONG (-11)

/* One timestamp: seconds since the Unix epoch (may be negative)
 * plus nanoseconds 0..999999999. */
typedef struct tushifs_time {
    int64_t sec;
    uint32_t nsec;
} tushifs_time_t;

/* Mounted filesystem state. Caller allocates (static storage in the
 * kernel); tushifs_mount initializes it. Do not copy after mounting. */
typedef struct tushifs {
    blockdev_t *dev;
    uint32_t total_blocks;
    uint32_t bitmap_start;
    uint32_t bitmap_blocks;
    uint32_t inode_start;
    uint32_t inode_blocks;
    uint32_t inode_count;
    uint32_t data_start;
    uint32_t data_blocks;
    uint32_t root_inode;
    uint32_t free_blocks;
    int mounted;
    /* Realtime clock for timestamp stamps, installed after mount
     * with tushifs_set_clock (mount zeroes it). NULL = no stamps.
     * Called under the caller's serialization, must not call back
     * into this API. */
    void (*now_fn)(void *ctx, tushifs_time_t *out);
    void *now_ctx;
    /* Scratch, owned by the module while a call is in flight:
     * buf = data/directory block, aux = bitmap/inode-table/superblock
     * block, indirect = indirect block. */
    uint8_t buf[TUSHIFS_BLOCK_SIZE];
    uint8_t aux[TUSHIFS_BLOCK_SIZE];
    uint8_t indirect[TUSHIFS_BLOCK_SIZE];
} tushifs_t;

#define TUSHIFS_TYPE_FILE 1u
#define TUSHIFS_TYPE_DIR  2u
#define TUSHIFS_TYPE_LINK 3u
/* Symlink target cap: the VFS path limit is 128 bytes. */
#define TUSHIFS_LINK_MAX 127u

typedef struct tushifs_stat {
    uint32_t inode;
    uint8_t is_dir;
    uint8_t type; /* TUSHIFS_TYPE_* (M14) */
    uint64_t size;
    uint16_t perms;
    uint32_t owner_uid;  /* M5/M6 review: real owner bits */
    uint32_t owner_gid;  /* M11 */
    uint32_t generation; /* bumped on unlink: fd identity */
    tushifs_time_t atime; /* epoch on pre-timestamp images */
    tushifs_time_t mtime;
    tushifs_time_t ctime;
} tushifs_stat_t;

/* CRC32 (IEEE 802.3, reflected, poly 0xEDB88320), exposed for tests. */
uint32_t tushifs_crc32(const void *data, uint64_t len);

/* Write a fresh empty filesystem (superblock, bitmap, inode table,
 * empty root directory). Destructive. Data blocks are NOT zeroed
 * (old contents remain in free blocks, never exposed via the FS).
 * The device must hold 1 MiB..256 MiB. Does not mount. */
int tushifs_format(blockdev_t *dev);

/* Mount. TUSHIFS_ERR_BLANK only if the WHOLE device is zero
 * (virgin disk; verified by a full scan), TUSHIFS_ERR_CORRUPT if
 * magic/version/geometry/checksums/root inode are invalid or the
 * fsck-lite scan finds bitmap/inode inconsistencies (referenced
 * block with bitmap bit clear, or a block referenced twice).
 * On failure *fs is left unmounted. */
int tushifs_mount(tushifs_t *fs, blockdev_t *dev);

int tushifs_stat(tushifs_t *fs, const char *path, tushifs_stat_t *out);

/* Install (or clear, fn == NULL) the realtime clock used for
 * timestamp stamps. Call after mount; mount resets it to NULL,
 * which is also how a read-only mount avoids atime writes. */
void tushifs_set_clock(tushifs_t *fs,
                       void (*fn)(void *ctx, tushifs_time_t *out),
                       void *ctx);

/* Set atime and/or mtime explicitly (NULL keeps the stored
 * value); ctime moves to now when a clock is installed. The
 * caller enforces permissions (owner/write rules live in the
 * VFS). nsec >= 1e9 is TUSHIFS_ERR_INVAL, nothing changes. */
int tushifs_set_times(tushifs_t *fs, const char *path,
                      const tushifs_time_t *atime,
                      const tushifs_time_t *mtime);

/* Set permission bits (low 12 bits: rwx + setuid/setgid/sticky
 * stored since M14; the VFS enforces sticky, setuid/setgid are
 * stored but never honoured at exec, declared). The VFS enforces
 * owner/group/other bits against the caller's uid/gid. */
int tushifs_chmod(tushifs_t *fs, const char *path, uint16_t perms);
/* Set owner uid/gid (M11; caller enforces privilege). */
int tushifs_chown(tushifs_t *fs, const char *path, uint32_t owner_uid,
                  uint32_t owner_gid);

/* Create a file (is_dir == 0) or directory (is_dir != 0). The parent
 * directory must exist; TUSHIFS_ERR_EXIST if the name is taken,
 * TUSHIFS_ERR_NOSPC if no inode (or no block to grow the parent) is
 * available. New files get perms 0644, directories 0755. */
int tushifs_create(tushifs_t *fs, const char *path, int is_dir);
int tushifs_create_owner(tushifs_t *fs, const char *path, int is_dir,
                         uint32_t owner_uid);
int tushifs_create_owner_gid(tushifs_t *fs, const char *path, int is_dir,
                             uint32_t owner_uid, uint32_t owner_gid);

/* Create a symlink at path pointing at target (1..127 bytes, no
 * control bytes; the target need not exist). TUSHIFS_ERR_EXIST
 * if the name is taken. The link itself is never followed by
 * this layer: stat reports type LINK, read returns the target
 * bytes, unlink/rename act on the link. */
int tushifs_symlink(tushifs_t *fs, const char *path, const char *target,
                    uint32_t owner_uid, uint32_t owner_gid);
/* Read a symlink target into buf (NUL-terminated when it fits);
 * *out_len gets the full target length. TUSHIFS_ERR_INVAL when
 * path exists but is not a symlink. */
int tushifs_readlink(tushifs_t *fs, const char *path, char *buf,
                     uint64_t cap, uint64_t *out_len);

/* Remove a file or an empty directory, freeing its blocks and inode.
 * The root directory cannot be unlinked. */
int tushifs_unlink(tushifs_t *fs, const char *path);

/* Read up to len bytes at off. Holes read as zeros. Reading at or past
 * EOF succeeds with *out_read == 0. out_read may be NULL. */
int tushifs_read(tushifs_t *fs, const char *path, uint64_t off,
                 void *buf, uint64_t len, uint64_t *out_read);

/* Write len bytes at off, extending the file and zero-filling any gap
 * (sparse holes). If the disk fills (or the max file size is hit) the
 * bytes that fit are written, *out_written reports how many, and
 * TUSHIFS_ERR_NOSPC is returned with the filesystem left consistent.
 * out_written may be NULL. */
int tushifs_write(tushifs_t *fs, const char *path, uint64_t off,
                  const void *buf, uint64_t len, uint64_t *out_written);

/* Resize a file. Shrinking frees blocks and zeroes the tail of the
 * last retained block; growing only extends size (holes read as
 * zeros). Directories cannot be truncated. */
int tushifs_truncate(tushifs_t *fs, const char *path, uint64_t size);

/* Call cb once per live entry of the directory at path (name is
 * NUL-terminated, valid only during the call; size is the entry's
 * inode size). If cb returns non-zero, iteration stops and that value
 * is returned. cb must not call into this API. */
int tushifs_list(tushifs_t *fs, const char *path,
                 int (*cb)(void *ctx, const char *name, int is_dir,
                           uint64_t size),
                 void *ctx);
/* Like tushifs_list but reports the raw inode type
 * (TUSHIFS_TYPE_*) so callers can tell symlinks apart (M14). */
int tushifs_list2(tushifs_t *fs, const char *path,
                  int (*cb)(void *ctx, const char *name, int type,
                            uint64_t size),
                  void *ctx);

/* Rename old_path to new_path (M12), same or different parent.
 * An existing destination file is replaced by a file; an existing
 * empty directory is replaced by a directory; type mismatches
 * return NOTDIR/ISDIR, non-empty destination dir NOTEMPTY, moving
 * a directory into its own subtree INVAL.
 * Ordering (review M3, no journaling -- crash windows declared):
 * replace swaps the destination dirent to the source inode in
 * one block write (the destination is never unlinked first, so
 * NOSPC cannot lose it), then removes the old name, then frees
 * the destination inode; a crash in between leaves both names
 * on the source inode and/or leaks the destination inode/blocks.
 * Non-replace pre-checks dir_add space, adds the new name before
 * removing the old: a crash leaves both names. There is no
 * linkcount, so both-names states are leaks, not hard links. */
int tushifs_rename(tushifs_t *fs, const char *old_path,
                   const char *new_path);
/* Flush device write cache (M12 fsync): every mutation already
 * rewrites the superblock and flushes, so this is the device
 * flush only. */
int tushifs_sync(tushifs_t *fs);

/* Data-block accounting of the mounted filesystem (0 if unmounted). */
uint64_t tushifs_free_blocks(tushifs_t *fs);
uint64_t tushifs_total_blocks(tushifs_t *fs);
/* statfs inode accounting: total + free inodes, free counted by
 * scanning the inode table. 0 or negative TUSHIFS_ERR_*. */
int tushifs_inode_counts(tushifs_t *fs, uint64_t *total_out,
                         uint64_t *free_out);

#endif
