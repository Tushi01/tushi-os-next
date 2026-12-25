/* FAT32 reader/writer for the EFI System Partition (M10).
 *
 * Pure module: no libc, no malloc. Only <stdint.h>/<stddef.h> plus the
 * block-device interface from "block.h" (drivers/block.h in the kernel
 * build; include path must cover both fs/ and drivers/, exactly like
 * fs/tushifs.h). All buffers are static members of fat32_t (three
 * 512-byte sector buffers), so one mounted filesystem costs ~1.7 KiB
 * of caller-provided storage and nothing on the heap. Intended users:
 * the ring-3 installer (blockdev shim over syscalls), the updater,
 * and host tests on a RAM disk.
 *
 * Threading: NOT thread-safe and NOT reentrant. Serialize every call
 * on a given fat32_t. Do not mount the same volume twice concurrently;
 * the one-sector FAT cache would go stale.
 *
 * Names: 8.3 only, no LFN. Path components are 1-8 chars, an optional
 * '.' and 1-3 char extension. Lowercase is accepted and stored
 * uppercase ("kernel.elf" -> "KERNEL.ELF"). Allowed characters:
 * A-Z a-z 0-9 and _ - $ ~ (anything else, including spaces and a
 * second '.', is FAT32_ERR_NAME). Components longer than 8.3 are
 * REJECTED, never truncated: "/KERNEL-PREV.ELF" fails, use a valid
 * 8.3 name for the backup kernel such as "/KERNOLD.ELF" or
 * "/KERNEL.BAK". Reserved DOS device names (CON, PRN, AUX, NUL,
 * COM1-9, LPT1-9) are rejected. Paths are absolute ("/EFI/BOOT/
 * BOOTX64.EFI"), depth <= FAT32_MAX_DEPTH components, no empty
 * components, no "." or "..", no trailing '/'.
 *
 * Format geometry (fat32_format): 512-byte sectors, 32 reserved
 * sectors, 2 FATs, FSInfo at sector 1 (copy at 7), backup boot sector
 * at 6, root directory cluster 2, media 0xF8, volume label entry in
 * the root. Sectors per cluster by volume size:
 *     <= 128 MiB: 1     <= 1 GiB: 2     <= 8 GiB: 8
 *     <= 32 GiB: 16     larger: 32
 * The volume must hold at least 65525 data clusters (the Microsoft
 * FAT32 minimum), so the smallest formattable volume is ~33 MiB;
 * smaller requests fail with FAT32_ERR_INVAL instead of producing a
 * non-conformant "FAT32" that Windows/UEFI may refuse. The volume ID
 * is deterministic (FNV-1a over label + geometry): identical images
 * get identical IDs, which is fine for an ESP and keeps builds
 * reproducible. Timestamps are fixed at 1980-01-01 00:00:00 (no RTC
 * dependency, reproducible images).
 *
 * Mount is more lenient than format: it accepts volumes made by other
 * tools (mtools mkfs.fat) including cluster counts below 65525, one
 * or two FATs, and any power-of-two cluster size up to 128 sectors.
 * It rejects non-512-byte sectors and FAT-mirroring-disabled volumes
 * with FAT32_ERR_UNSUPP, and structurally invalid BPBs with
 * FAT32_ERR_CORRUPT.
 *
 * Write semantics: fat32_write_file creates missing parent
 * directories, writes the new data to a fresh cluster chain, flushes,
 * and only then repoints the directory entry and frees the old chain.
 * A crash mid-write therefore leaves either the old file intact or
 * the new file complete (plus possibly leaked clusters), never a
 * directory entry pointing at half-written data. The price: an
 * overwrite needs free space for the new copy while the old still
 * exists. Every mutating call ends with a device flush (if the driver
 * provides one). There is no journaling.
 *
 * FSInfo free-cluster count is maintained when the mounted volume had
 * a valid one; if it was "unknown" (0xFFFFFFFF) it stays unknown,
 * which the spec allows.
 *
 * Errors: 0 on success, otherwise a negative FAT32_ERR_* below. Any
 * block-device failure is reported as FAT32_ERR_IO (the underlying
 * BLOCK_ERR_* detail is not propagated).
 */
#ifndef TUSHI_FS_FAT32_H
#define TUSHI_FS_FAT32_H

#include <stdint.h>
#include <stddef.h>
#include "block.h"

#define FAT32_SECTOR_SIZE 512u
#define FAT32_MAX_DEPTH   8u   /* path components, e.g. EFI/BOOT/BOOTX64.EFI = 3 */
#define FAT32_LABEL_MAX   11u

#define FAT32_ERR_INVAL   (-1) /* bad argument / not mounted / bad geometry */
#define FAT32_ERR_NOENT   (-2) /* file or directory does not exist */
#define FAT32_ERR_NOSPC   (-3) /* volume full */
#define FAT32_ERR_NOTDIR  (-4) /* path component is a file, not a directory */
#define FAT32_ERR_ISDIR   (-5) /* expected a file, found a directory */
#define FAT32_ERR_CORRUPT (-6) /* on-disk structures invalid */
#define FAT32_ERR_IO      (-7) /* block device read/write/flush failed */
#define FAT32_ERR_NAME    (-8) /* component is not valid 8.3 (see above) */
#define FAT32_ERR_TOOSMALL (-9) /* read buffer smaller than the file */
#define FAT32_ERR_UNSUPP  (-10) /* valid FAT, unsupported variant */

typedef struct fat32 {
    blockdev_t *dev;
    uint64_t start_lba;        /* partition start on the device */
    uint32_t total_sectors;    /* partition size from the BPB */
    uint32_t fat_start;        /* relative sector of FAT #1 */
    uint32_t fat_size;         /* sectors per FAT */
    uint32_t data_start;       /* relative sector of cluster 2 */
    uint32_t cluster_count;    /* data clusters; valid ids 2..count+1 */
    uint32_t root_cluster;
    uint32_t fsinfo_sector;    /* relative, 0xFFFF = none */
    uint32_t free_clusters;    /* 0xFFFFFFFF = unknown */
    uint32_t next_free_hint;
    uint8_t sectors_per_cluster;
    uint8_t num_fats;
    int mounted;
    /* Scratch, owned by the module while a call is in flight.
     * fat_buf caches one FAT sector (written back to every FAT). */
    uint8_t fat_buf[FAT32_SECTOR_SIZE];
    uint32_t fat_buf_sector;   /* relative sector cached, ~0u = none */
    int fat_buf_dirty;
    uint8_t sec[FAT32_SECTOR_SIZE];
    uint8_t aux[FAT32_SECTOR_SIZE];
} fat32_t;

/* Write a fresh empty FAT32 volume in [start_lba, start_lba +
 * sector_count) of dev. Destructive. label may be NULL ("TUSHI ESP");
 * otherwise 1-11 chars of A-Z a-z 0-9 space _ -, stored uppercase and
 * space-padded. Data clusters other than the root are NOT zeroed.
 * Does not mount. The boot sector is written last, so an interrupted
 * format does not mount as a half-filesystem. */
int fat32_format(blockdev_t *dev, uint64_t start_lba,
                 uint64_t sector_count, const char *label);

/* Mount the FAT32 volume starting at start_lba. On failure *fs is
 * left unmounted. */
int fat32_mount(fat32_t *fs, blockdev_t *dev, uint64_t start_lba);

/* Create or overwrite the file at path with len bytes from data
 * (data may be NULL only when len == 0), creating parent directories
 * as needed. len must fit the 32-bit FAT file size. See the header
 * comment for crash/space semantics. */
int fat32_write_file(fat32_t *fs, const char *path, const uint8_t *data,
                     uint64_t len);

/* Read the whole file at path into buf. If cap < file size, returns
 * FAT32_ERR_TOOSMALL, sets *len_out (if non-NULL) to the file size
 * and writes nothing. On success *len_out is the file size. */
int fat32_read_file(fat32_t *fs, const char *path, uint8_t *buf,
                    uint64_t cap, uint64_t *len_out);

/* Size of the file at path. FAT32_ERR_ISDIR for directories. */
int fat32_file_size(fat32_t *fs, const char *path, uint64_t *size_out);

/* Flush the FAT cache, FSInfo and the device. Mutating calls already
 * flush; this is for explicit sync points. */
int fat32_flush(fat32_t *fs);

#endif /* TUSHI_FS_FAT32_H */
