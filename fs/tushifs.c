/* TushiFS v1 implementation. Format, geometry, crash-ordering rules
 * and limits are documented in tushifs.h.
 *
 * Freestanding-safe: no libc calls at all (own mem helpers below),
 * only <stdint.h>/<stddef.h> via the header. Single-threaded: the
 * caller serializes all calls; scratch buffers live in tushifs_t
 * (buf = data/dir block, aux = bitmap/inode-table/superblock block,
 * indirect = indirect block / collected indirect entries). Helpers
 * state which scratch they clobber; callers must not hold live data
 * in a buffer a helper clobbers. */
#include "tushifs.h"

/* ---- own mem helpers (no string.h in the kernel) ---- */

static void mem_set(void *dst, uint8_t v, uint64_t n)
{
    uint8_t *d = (uint8_t *)dst;
    while (n--)
        *d++ = v;
}

static void mem_copy(void *dst, const void *src, uint64_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--)
        *d++ = *s++;
}

static int mem_cmp(const void *a, const void *b, uint64_t n)
{
    const uint8_t *x = (const uint8_t *)a;
    const uint8_t *y = (const uint8_t *)b;
    while (n--) {
        if (*x != *y)
            return (int)*x - (int)*y;
        x++;
        y++;
    }
    return 0;
}

static uint64_t str_len(const char *s)
{
    uint64_t n = 0;
    while (s[n])
        n++;
    return n;
}

static uint64_t min_u64(uint64_t a, uint64_t b)
{
    return a < b ? a : b;
}

/* ---- CRC32 (IEEE, reflected) ---- */

static uint32_t crc_update(uint32_t crc, const uint8_t *p, uint64_t n)
{
    while (n--) {
        int k;
        crc ^= *p++;
        for (k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc;
}

uint32_t tushifs_crc32(const void *data, uint64_t len)
{
    if (!data)
        return 0;
    return crc_update(0xFFFFFFFFu, (const uint8_t *)data, len) ^ 0xFFFFFFFFu;
}

/* CRC32 of a struct with its checksum field treated as zero. */
static uint32_t crc_zeroed_field(const uint8_t *p, uint64_t total,
                                uint64_t field_off)
{
    static const uint8_t zeros[4] = { 0, 0, 0, 0 };
    uint32_t crc = 0xFFFFFFFFu;
    crc = crc_update(crc, p, field_off);
    crc = crc_update(crc, zeros, 4);
    crc = crc_update(crc, p + field_off + 4, total - field_off - 4);
    return crc ^ 0xFFFFFFFFu;
}

/* ---- on-disk structures (little-endian; see tushifs.h) ---- */

#define SB_MAGIC "TUSHIFS1"
#define SB_VERSION 1u
#define INODE_FREE 0u
#define INODE_FILE 1u
#define INODE_DIR  2u
#define INODE_LINK 3u
#define ROOT_INODE 1u
#define INODES_PER_BLOCK (TUSHIFS_BLOCK_SIZE / 128u)
#define DIRENTS_PER_BLOCK (TUSHIFS_BLOCK_SIZE / 64u)
#define BITS_PER_BITMAP_BLOCK (TUSHIFS_BLOCK_SIZE * 8u)
#define MIN_BLOCKS 256u    /* 1 MiB */
#define MAX_BLOCKS 65536u  /* 256 MiB */

typedef struct {
    char magic[8];
    uint32_t version;
    uint32_t block_size;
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
    uint32_t checksum;
    uint8_t reserved[TUSHIFS_BLOCK_SIZE - 60u];
} sb_t;
_Static_assert(sizeof(sb_t) == TUSHIFS_BLOCK_SIZE, "sb_t size");
_Static_assert(offsetof(sb_t, checksum) == 56, "sb_t checksum offset");

typedef struct {
    uint8_t type;
    uint8_t flags;
    uint16_t perms;
    uint32_t reserved0;
    uint64_t size;
    uint32_t direct[TUSHIFS_DIRECT];
    uint32_t indirect;
    uint32_t checksum;
    uint32_t owner_uid;  /* was reserved: old images read as root */
    uint32_t generation; /* was reserved: bumped on unlink */
    uint32_t owner_gid;  /* M11, was reserved: old images read as 0 */
    /* Timestamps in the old reserved tail: pre-timestamp images
     * have zeros here and read as epoch, no migration needed. */
    uint32_t atime_nsec;
    int64_t atime_sec;
    uint32_t mtime_nsec;
    uint32_t reserved_ts0;
    int64_t mtime_sec;
    uint32_t ctime_nsec;
    uint32_t reserved_ts1;
    int64_t ctime_sec;
} inode_t;
_Static_assert(sizeof(inode_t) == 128, "inode_t size");
_Static_assert(offsetof(inode_t, checksum) == 68, "inode_t checksum offset");
_Static_assert(offsetof(inode_t, atime_nsec) == 84, "atime_nsec offset");
_Static_assert(offsetof(inode_t, atime_sec) == 88, "atime_sec offset");
_Static_assert(offsetof(inode_t, mtime_sec) == 104, "mtime_sec offset");
_Static_assert(offsetof(inode_t, ctime_sec) == 120, "ctime_sec offset");

typedef struct {
    uint32_t inode;
    uint8_t type;
    uint8_t name_len;
    char name[50];
    uint8_t pad[8];
} dirent_t;
_Static_assert(sizeof(dirent_t) == 64, "dirent_t size");

typedef struct {
    uint32_t total_blocks;
    uint32_t bitmap_blocks;
    uint32_t inode_blocks;
    uint32_t inode_count;
    uint32_t data_start;
    uint32_t data_blocks;
} geometry_t;

static void compute_geometry(uint32_t total_blocks, geometry_t *g)
{
    uint32_t inodes = total_blocks / 4u; /* one inode per 16 KiB */
    if (inodes < 64u)
        inodes = 64u;
    if (inodes > 4096u)
        inodes = 4096u;
    g->total_blocks = total_blocks;
    g->inode_count = inodes;
    g->inode_blocks = (inodes + INODES_PER_BLOCK - 1u) / INODES_PER_BLOCK;
    g->bitmap_blocks = 1u;
    for (;;) {
        uint32_t need;
        g->data_start = 1u + g->bitmap_blocks + g->inode_blocks;
        g->data_blocks = total_blocks - g->data_start;
        need = (g->data_blocks + BITS_PER_BITMAP_BLOCK - 1u)
               / BITS_PER_BITMAP_BLOCK;
        if (need == g->bitmap_blocks)
            break;
        g->bitmap_blocks = need;
    }
}

/* ---- raw block IO ---- */

static int dev_block_read(blockdev_t *dev, uint32_t blk, void *buf)
{
    return dev->read(dev->ctx, (uint64_t)blk * 8u, 8u, buf) ? TUSHIFS_ERR_IO : 0;
}

static int dev_block_write(blockdev_t *dev, uint32_t blk, const void *buf)
{
    return dev->write(dev->ctx, (uint64_t)blk * 8u, 8u, buf) ? TUSHIFS_ERR_IO : 0;
}

/* Bounds-checked against the mounted geometry: a corrupt block number
 * is reported, never accessed. */
static int blk_read(tushifs_t *fs, uint32_t blk, void *buf)
{
    if (blk >= fs->total_blocks)
        return TUSHIFS_ERR_CORRUPT;
    return dev_block_read(fs->dev, blk, buf);
}

static int blk_write(tushifs_t *fs, uint32_t blk, const void *buf)
{
    if (blk >= fs->total_blocks)
        return TUSHIFS_ERR_CORRUPT;
    return dev_block_write(fs->dev, blk, buf);
}

static int ptr_valid(tushifs_t *fs, uint32_t blk)
{
    return blk >= fs->data_start && blk < fs->total_blocks;
}

static int flush_dev(blockdev_t *dev)
{
    if (dev->flush && dev->flush(dev->ctx))
        return TUSHIFS_ERR_IO;
    return 0;
}

/* Rewrite the superblock (free_blocks) — clobbers aux. Only called at
 * the end of a mutating operation, when no scratch is live. */
static int sync_super(tushifs_t *fs)
{
    sb_t *sb = (sb_t *)fs->aux;
    mem_set(sb, 0, sizeof(*sb));
    mem_copy(sb->magic, SB_MAGIC, 8);
    sb->version = SB_VERSION;
    sb->block_size = TUSHIFS_BLOCK_SIZE;
    sb->total_blocks = fs->total_blocks;
    sb->bitmap_start = fs->bitmap_start;
    sb->bitmap_blocks = fs->bitmap_blocks;
    sb->inode_start = fs->inode_start;
    sb->inode_blocks = fs->inode_blocks;
    sb->inode_count = fs->inode_count;
    sb->data_start = fs->data_start;
    sb->data_blocks = fs->data_blocks;
    sb->root_inode = fs->root_inode;
    sb->free_blocks = fs->free_blocks;
    sb->checksum = crc_zeroed_field(fs->aux, sizeof(sb_t),
                                    offsetof(sb_t, checksum));
    return blk_write(fs, 0, fs->aux);
}

static int finish_mutation(tushifs_t *fs)
{
    int rc = sync_super(fs);
    if (rc)
        return rc;
    return flush_dev(fs->dev);
}

/* ---- inodes (clobber aux) ---- */

static uint32_t inode_checksum(const inode_t *in)
{
    return crc_zeroed_field((const uint8_t *)in, sizeof(inode_t),
                            offsetof(inode_t, checksum));
}

static int inode_read(tushifs_t *fs, uint32_t ino, inode_t *out)
{
    uint32_t blk, i;
    int rc;
    if (ino < 1u || ino >= fs->inode_count)
        return TUSHIFS_ERR_CORRUPT;
    blk = fs->inode_start + ino / INODES_PER_BLOCK;
    rc = blk_read(fs, blk, fs->aux);
    if (rc)
        return rc;
    mem_copy(out, fs->aux + (ino % INODES_PER_BLOCK) * sizeof(inode_t),
             sizeof(inode_t));
    if (out->checksum != inode_checksum(out))
        return TUSHIFS_ERR_CORRUPT;
    if (out->type > INODE_LINK)
        return TUSHIFS_ERR_CORRUPT;
    /* A crafted inode with a valid checksum but impossible
     * nanoseconds is corruption, never a time to report. */
    if (out->atime_nsec >= 1000000000u ||
        out->mtime_nsec >= 1000000000u ||
        out->ctime_nsec >= 1000000000u)
        return TUSHIFS_ERR_CORRUPT;
    if (out->size > TUSHIFS_MAX_FILE)
        return TUSHIFS_ERR_CORRUPT;
    if (out->type == INODE_DIR && (out->size % sizeof(dirent_t)) != 0)
        return TUSHIFS_ERR_CORRUPT;
    for (i = 0; i < TUSHIFS_DIRECT; i++)
        if (out->direct[i] && !ptr_valid(fs, out->direct[i]))
            return TUSHIFS_ERR_CORRUPT;
    if (out->indirect && !ptr_valid(fs, out->indirect))
        return TUSHIFS_ERR_CORRUPT;
    return 0;
}

static int inode_write(tushifs_t *fs, uint32_t ino, const inode_t *in)
{
    inode_t tmp;
    uint32_t blk;
    int rc;
    mem_copy(&tmp, in, sizeof(tmp));
    if (ino < 1u || ino >= fs->inode_count)
        return TUSHIFS_ERR_CORRUPT;
    tmp.checksum = inode_checksum(&tmp);
    blk = fs->inode_start + ino / INODES_PER_BLOCK;
    rc = blk_read(fs, blk, fs->aux);
    if (rc)
        return rc;
    mem_copy(fs->aux + (ino % INODES_PER_BLOCK) * sizeof(inode_t), &tmp,
             sizeof(inode_t));
    return blk_write(fs, blk, fs->aux);
}

/* ---- timestamps ----
 * All stamps are no-ops without an installed clock (host tools
 * that never set one, read-only mounts): stored times then stay
 * exactly as they were, epoch on old images. */

static int fs_now(tushifs_t *fs, tushifs_time_t *out)
{
    if (!fs->now_fn)
        return 0;
    fs->now_fn(fs->now_ctx, out);
    if (out->nsec >= 1000000000u)
        out->nsec = 999999999u; /* a broken clock must not corrupt */
    return 1;
}

static void inode_set_atime(inode_t *in, const tushifs_time_t *t)
{
    in->atime_sec = t->sec;
    in->atime_nsec = t->nsec;
}
static void inode_set_mtime(inode_t *in, const tushifs_time_t *t)
{
    in->mtime_sec = t->sec;
    in->mtime_nsec = t->nsec;
}
static void inode_set_ctime(inode_t *in, const tushifs_time_t *t)
{
    in->ctime_sec = t->sec;
    in->ctime_nsec = t->nsec;
}

/* Stamp mtime+ctime (content change) / ctime only (metadata
 * change) on an inode copy the caller is about to write. */
static void stamp_mtime_ctime(tushifs_t *fs, inode_t *in)
{
    tushifs_time_t now;
    if (fs_now(fs, &now)) {
        inode_set_mtime(in, &now);
        inode_set_ctime(in, &now);
    }
}
static void stamp_ctime(tushifs_t *fs, inode_t *in)
{
    tushifs_time_t now;
    if (fs_now(fs, &now))
        inode_set_ctime(in, &now);
}

/* Stamp a parent directory's mtime+ctime and persist it. The
 * parent copy must be current (size included): dir_add updates
 * it in place, dir_remove/dir_replace_entry never change size. */
static int stamp_parent(tushifs_t *fs, uint32_t parent_ino,
                        inode_t *parent)
{
    tushifs_time_t now;
    if (!fs_now(fs, &now))
        return 0;
    inode_set_mtime(parent, &now);
    inode_set_ctime(parent, &now);
    return inode_write(fs, parent_ino, parent);
}

static int time_cmp(int64_t a_sec, uint32_t a_nsec,
                    int64_t b_sec, uint32_t b_nsec)
{
    if (a_sec != b_sec)
        return a_sec < b_sec ? -1 : 1;
    if (a_nsec != b_nsec)
        return a_nsec < b_nsec ? -1 : 1;
    return 0;
}

/* relatime atime update after a read/list, best-effort: a
 * failed atime write never fails the read that already
 * succeeded. Updates only when atime <= mtime, atime <= ctime
 * or atime is over 24 h old, like Linux's default mount. */
static void stamp_atime_relatime(tushifs_t *fs, uint32_t ino,
                                 inode_t *in)
{
    tushifs_time_t now;
    if (!fs_now(fs, &now))
        return;
    if (time_cmp(in->atime_sec, in->atime_nsec,
                 in->mtime_sec, in->mtime_nsec) > 0 &&
        time_cmp(in->atime_sec, in->atime_nsec,
                 in->ctime_sec, in->ctime_nsec) > 0 &&
        in->atime_sec > now.sec - 86400)
        return; /* atime already fresh */
    inode_set_atime(in, &now);
    if (inode_write(fs, ino, in) == 0)
        (void)finish_mutation(fs);
}

static int inode_alloc(tushifs_t *fs, uint32_t *ino_out)
{
    uint32_t ino;
    for (ino = 1u; ino < fs->inode_count; ino++) {
        inode_t in;
        int rc = inode_read(fs, ino, &in);
        if (rc)
            return rc;
        if (in.type == INODE_FREE) {
            *ino_out = ino;
            return 0;
        }
    }
    return TUSHIFS_ERR_NOSPC;
}

/* ---- data-block bitmap (clobbers aux) ---- */

/* Set the bit and write the bitmap block before the caller references
 * the block from any inode. */
static int alloc_block(tushifs_t *fs, uint32_t *abs_out)
{
    uint32_t b;
    if (fs->free_blocks == 0)
        return TUSHIFS_ERR_NOSPC;
    for (b = 0; b < fs->bitmap_blocks; b++) {
        uint32_t byte_i;
        int rc = blk_read(fs, fs->bitmap_start + b, fs->aux);
        if (rc)
            return rc;
        for (byte_i = 0; byte_i < TUSHIFS_BLOCK_SIZE; byte_i++) {
            uint32_t bit;
            if (fs->aux[byte_i] == 0xFFu)
                continue;
            for (bit = 0; bit < 8u; bit++) {
                uint32_t idx = b * BITS_PER_BITMAP_BLOCK + byte_i * 8u + bit;
                if (idx >= fs->data_blocks)
                    return TUSHIFS_ERR_NOSPC;
                if (!(fs->aux[byte_i] & (uint8_t)(1u << bit))) {
                    fs->aux[byte_i] |= (uint8_t)(1u << bit);
                    rc = blk_write(fs, fs->bitmap_start + b, fs->aux);
                    if (rc)
                        return rc;
                    fs->free_blocks--;
                    *abs_out = fs->data_start + idx;
                    return 0;
                }
            }
        }
    }
    return TUSHIFS_ERR_NOSPC;
}

static int bitmap_test(tushifs_t *fs, uint32_t abs_blk, int *used_out)
{
    uint32_t idx, b;
    int rc;
    if (!ptr_valid(fs, abs_blk))
        return TUSHIFS_ERR_CORRUPT;
    idx = abs_blk - fs->data_start;
    b = idx / BITS_PER_BITMAP_BLOCK;
    rc = blk_read(fs, fs->bitmap_start + b, fs->aux);
    if (rc)
        return rc;
    *used_out = (fs->aux[(idx % BITS_PER_BITMAP_BLOCK) / 8u]
                 >> (idx % 8u)) & 1u;
    return 0;
}

/* Caller must already have removed every inode reference to the block
 * (see ordering rules in the header). Double-free is corruption. */
static int free_block(tushifs_t *fs, uint32_t abs_blk)
{
    uint32_t idx, b;
    int used, rc;
    rc = bitmap_test(fs, abs_blk, &used);
    if (rc)
        return rc;
    if (!used)
        return TUSHIFS_ERR_CORRUPT;
    idx = abs_blk - fs->data_start;
    b = idx / BITS_PER_BITMAP_BLOCK;
    /* aux still holds the bitmap block from bitmap_test. */
    fs->aux[(idx % BITS_PER_BITMAP_BLOCK) / 8u] &=
        (uint8_t)~(1u << (idx % 8u));
    rc = blk_write(fs, fs->bitmap_start + b, fs->aux);
    if (rc)
        return rc;
    fs->free_blocks++;
    return 0;
}

/* ---- file block mapping ---- */

/* Resolve file block idx to an absolute block, 0 = hole.
 * Clobbers indirect when idx >= TUSHIFS_DIRECT. */
static int block_ptr(tushifs_t *fs, const inode_t *in, uint32_t idx,
                     uint32_t *abs_out)
{
    uint32_t entry;
    int rc;
    if (idx < TUSHIFS_DIRECT) {
        *abs_out = in->direct[idx];
        return 0;
    }
    if (idx >= TUSHIFS_DIRECT + TUSHIFS_INDIRECT)
        return TUSHIFS_ERR_CORRUPT;
    if (!in->indirect) {
        *abs_out = 0;
        return 0;
    }
    rc = blk_read(fs, in->indirect, fs->indirect);
    if (rc)
        return rc;
    mem_copy(&entry,
             fs->indirect + (idx - TUSHIFS_DIRECT) * sizeof(uint32_t),
             sizeof(entry));
    if (entry && !ptr_valid(fs, entry))
        return TUSHIFS_ERR_CORRUPT;
    *abs_out = entry;
    return 0;
}

/* Clobbers indirect when idx >= TUSHIFS_DIRECT (indirect block must
 * already exist in that case). */
static int set_block_ptr(tushifs_t *fs, inode_t *in, uint32_t idx,
                         uint32_t abs_blk)
{
    int rc;
    if (idx < TUSHIFS_DIRECT) {
        in->direct[idx] = abs_blk;
        return 0;
    }
    rc = blk_read(fs, in->indirect, fs->indirect);
    if (rc)
        return rc;
    mem_copy(fs->indirect + (idx - TUSHIFS_DIRECT) * sizeof(uint32_t),
             &abs_blk, sizeof(abs_blk));
    return blk_write(fs, in->indirect, fs->indirect);
}

/* Allocate + zero a data block for file block idx if it is a hole.
 * The inode copy is updated but NOT written; the caller persists it
 * after the data. Clobbers buf, aux and indirect. */
static int grow_block(tushifs_t *fs, inode_t *in, uint32_t idx,
                      uint32_t *abs_out, int *is_new)
{
    uint32_t abs_blk;
    int rc = block_ptr(fs, in, idx, &abs_blk);
    if (rc)
        return rc;
    if (abs_blk) {
        *abs_out = abs_blk;
        *is_new = 0;
        return 0;
    }
    uint32_t new_indirect = 0;
    if (idx >= TUSHIFS_DIRECT && !in->indirect) {
        rc = alloc_block(fs, &abs_blk);
        if (rc)
            return rc;
        mem_set(fs->buf, 0, TUSHIFS_BLOCK_SIZE);
        rc = blk_write(fs, abs_blk, fs->buf);
        if (rc) {
            (void)free_block(fs, abs_blk);
            return rc;
        }
        in->indirect = abs_blk;
        new_indirect = abs_blk;
    }
    rc = alloc_block(fs, &abs_blk);
    if (rc) {
        if (new_indirect) {
            (void)free_block(fs, new_indirect);
            in->indirect = 0;
        }
        return rc;
    }
    mem_set(fs->buf, 0, TUSHIFS_BLOCK_SIZE);
    rc = blk_write(fs, abs_blk, fs->buf);
    if (rc) {
        (void)free_block(fs, abs_blk);
        if (new_indirect) {
            (void)free_block(fs, new_indirect);
            in->indirect = 0;
        }
        return rc;
    }
    rc = set_block_ptr(fs, in, idx, abs_blk);
    if (rc) {
        (void)free_block(fs, abs_blk);
        if (new_indirect) {
            (void)free_block(fs, new_indirect);
            in->indirect = 0;
        }
        return rc;
    }
    *abs_out = abs_blk;
    *is_new = 1;
    return 0;
}

/* Collect every block an inode references, validating range, bitmap
 * bit and duplicates BEFORE the caller mutates anything. Direct
 * pointers go to direct_out[12]; indirect entries are left in
 * fs->indirect as a uint32_t array (zeroed if there is no indirect
 * block); *indirect_blk_out is the indirect block itself or 0.
 * Clobbers aux and indirect. */
static int collect_blocks(tushifs_t *fs, const inode_t *in,
                          uint32_t direct_out[TUSHIFS_DIRECT],
                          uint32_t *indirect_blk_out)
{
    uint32_t i, j;
    int rc;
    for (i = 0; i < TUSHIFS_DIRECT; i++)
        direct_out[i] = in->direct[i];
    *indirect_blk_out = in->indirect;
    if (in->indirect) {
        rc = blk_read(fs, in->indirect, fs->indirect);
        if (rc)
            return rc;
    } else {
        mem_set(fs->indirect, 0, TUSHIFS_BLOCK_SIZE);
    }
    /* Range + bitmap validation for every referenced block. */
    for (i = 0; i < TUSHIFS_DIRECT + TUSHIFS_INDIRECT + 1u; i++) {
        uint32_t blk;
        int used;
        if (i < TUSHIFS_DIRECT)
            blk = direct_out[i];
        else if (i < TUSHIFS_DIRECT + TUSHIFS_INDIRECT)
            mem_copy(&blk,
                     fs->indirect + (i - TUSHIFS_DIRECT) * sizeof(uint32_t),
                     sizeof(blk));
        else
            blk = *indirect_blk_out;
        if (!blk)
            continue;
        rc = bitmap_test(fs, blk, &used);
        if (rc)
            return rc;
        if (!used)
            return TUSHIFS_ERR_CORRUPT;
        /* Duplicate check against all earlier slots. */
        for (j = 0; j < i; j++) {
            uint32_t other;
            if (j < TUSHIFS_DIRECT)
                other = direct_out[j];
            else if (j < TUSHIFS_DIRECT + TUSHIFS_INDIRECT)
                mem_copy(&other,
                         fs->indirect + (j - TUSHIFS_DIRECT) * sizeof(uint32_t),
                         sizeof(other));
            else
                other = *indirect_blk_out;
            if (other == blk)
                return TUSHIFS_ERR_CORRUPT;
        }
    }
    return 0;
}

static uint32_t indirect_entry(tushifs_t *fs, uint32_t i)
{
    uint32_t v;
    mem_copy(&v, fs->indirect + i * sizeof(uint32_t), sizeof(v));
    return v;
}

/* ---- paths and directories ---- */

static int check_mounted(tushifs_t *fs)
{
    if (!fs || !fs->mounted || !fs->dev)
        return TUSHIFS_ERR_INVAL;
    return 0;
}

static int validate_component(const char *name, uint64_t len)
{
    uint64_t i;
    if (len == 0)
        return TUSHIFS_ERR_INVAL;
    if (len > TUSHIFS_NAME_MAX)
        return TUSHIFS_ERR_NAMETOOLONG;
    if ((len == 1 && name[0] == '.')
        || (len == 2 && name[0] == '.' && name[1] == '.'))
        return TUSHIFS_ERR_INVAL;
    for (i = 0; i < len; i++) {
        uint8_t c = (uint8_t)name[i];
        if (c < 0x20u || c == 0x7fu || c == '/')
            return TUSHIFS_ERR_INVAL;
    }
    return 0;
}

/* Scan a directory for name. Clobbers buf (and indirect for huge
 * directories). */
static int dir_lookup(tushifs_t *fs, const inode_t *dir, const char *name,
                      uint64_t name_len, uint32_t *ino_out,
                      uint8_t *type_out)
{
    uint64_t entries = dir->size / sizeof(dirent_t);
    uint64_t e;
    for (e = 0; e < entries; e++) {
        dirent_t de;
        if (e % DIRENTS_PER_BLOCK == 0) {
            uint32_t abs_blk;
            int rc = block_ptr(fs, dir, (uint32_t)(e / DIRENTS_PER_BLOCK),
                               &abs_blk);
            if (rc)
                return rc;
            if (!abs_blk)
                return TUSHIFS_ERR_CORRUPT; /* directories are never sparse */
            rc = blk_read(fs, abs_blk, fs->buf);
            if (rc)
                return rc;
        }
        mem_copy(&de, fs->buf + (e % DIRENTS_PER_BLOCK) * sizeof(dirent_t),
                 sizeof(de));
        if (!de.inode)
            continue;
        if (de.inode >= fs->inode_count || de.name_len == 0
            || de.name_len > TUSHIFS_NAME_MAX
            || (de.type < INODE_FILE || de.type > INODE_LINK)
            || validate_component(de.name, de.name_len) != 0)
            return TUSHIFS_ERR_CORRUPT;
        if (de.name_len == name_len && mem_cmp(de.name, name, name_len) == 0) {
            *ino_out = de.inode;
            *type_out = de.type;
            return 0;
        }
    }
    return TUSHIFS_ERR_NOENT;
}

/* Resolve path[0..path_len) to an inode. */
static int resolve_n(tushifs_t *fs, const char *path, uint64_t path_len,
                     uint32_t *ino_out, inode_t *inode_out)
{
    uint32_t cur_ino = fs->root_inode;
    inode_t cur;
    uint64_t pos = 1;
    int rc;
    if (path_len == 0 || path[0] != '/')
        return TUSHIFS_ERR_INVAL;
    rc = inode_read(fs, cur_ino, &cur);
    if (rc)
        return rc;
    if (cur.type != INODE_DIR)
        return TUSHIFS_ERR_CORRUPT;
    while (pos < path_len) {
        uint64_t start = pos, len;
        uint32_t child_ino;
        uint8_t child_type;
        while (pos < path_len && path[pos] != '/')
            pos++;
        len = pos - start;
        rc = validate_component(path + start, len);
        if (rc)
            return rc;
        if (cur.type != INODE_DIR)
            return TUSHIFS_ERR_NOTDIR;
        rc = dir_lookup(fs, &cur, path + start, len, &child_ino, &child_type);
        if (rc)
            return rc;
        rc = inode_read(fs, child_ino, &cur);
        if (rc)
            return rc;
        if (cur.type == INODE_FREE || cur.type != child_type)
            return TUSHIFS_ERR_CORRUPT;
        cur_ino = child_ino;
        if (pos < path_len) {
            pos++; /* skip '/' */
            if (pos == path_len)
                return TUSHIFS_ERR_INVAL; /* trailing slash */
        }
    }
    *ino_out = cur_ino;
    mem_copy(inode_out, &cur, sizeof(cur));
    return 0;
}

static int resolve(tushifs_t *fs, const char *path, uint32_t *ino_out,
                   inode_t *inode_out)
{
    if (!path)
        return TUSHIFS_ERR_INVAL;
    return resolve_n(fs, path, str_len(path), ino_out, inode_out);
}

/* Split path into parent directory + final component. */
static int resolve_parent(tushifs_t *fs, const char *path,
                          uint32_t *parent_ino_out, inode_t *parent_out,
                          char name_out[TUSHIFS_NAME_MAX + 1u],
                          uint64_t *name_len_out)
{
    uint64_t len, i, slash = 0;
    int rc;
    if (!path)
        return TUSHIFS_ERR_INVAL;
    len = str_len(path);
    if (len == 0 || path[0] != '/')
        return TUSHIFS_ERR_INVAL;
    for (i = 0; i < len; i++)
        if (path[i] == '/')
            slash = i;
    /* Final component is path[slash+1..len); empty means "/" or a
     * trailing slash, both invalid here. */
    rc = validate_component(path + slash + 1, len - slash - 1);
    if (rc)
        return rc;
    if (slash > 0 && path[slash - 1] == '/')
        return TUSHIFS_ERR_INVAL; /* empty component before the name */
    rc = resolve_n(fs, path, slash == 0 ? 1 : slash,
                   parent_ino_out, parent_out);
    if (rc)
        return rc;
    if (parent_out->type != INODE_DIR)
        return TUSHIFS_ERR_NOTDIR;
    mem_copy(name_out, path + slash + 1, len - slash - 1);
    name_out[len - slash - 1] = '\0';
    *name_len_out = len - slash - 1;
    return 0;
}

static void fill_dirent(dirent_t *de, uint32_t ino, uint8_t type,
                        const char *name, uint64_t name_len)
{
    mem_set(de, 0, sizeof(*de));
    de->inode = ino;
    de->type = type;
    de->name_len = (uint8_t)name_len;
    mem_copy(de->name, name, name_len);
}

/* Add an entry to a directory, reusing a free slot or appending
 * (growing the directory by one block when needed, persisting the
 * parent inode after the dirent block). parent is updated in place.
 * Clobbers buf, aux and indirect. */
static int dir_add(tushifs_t *fs, uint32_t parent_ino, inode_t *parent,
                   const char *name, uint64_t name_len,
                   uint32_t child_ino, uint8_t child_type)
{
    uint64_t entries = parent->size / sizeof(dirent_t);
    uint64_t e;
    dirent_t de;
    fill_dirent(&de, child_ino, child_type, name, name_len);
    for (e = 0; e < entries; e++) {
        uint32_t slot_ino;
        if (e % DIRENTS_PER_BLOCK == 0) {
            uint32_t abs_blk;
            int rc = block_ptr(fs, parent,
                               (uint32_t)(e / DIRENTS_PER_BLOCK), &abs_blk);
            if (rc)
                return rc;
            if (!abs_blk)
                return TUSHIFS_ERR_CORRUPT;
            rc = blk_read(fs, abs_blk, fs->buf);
            if (rc)
                return rc;
            /* Remember the block for the write-back below via a
             * second block_ptr call would clobber nothing (direct) or
             * indirect only; keep it simple and recompute. */
        }
        mem_copy(&slot_ino,
                 fs->buf + (e % DIRENTS_PER_BLOCK) * sizeof(dirent_t),
                 sizeof(slot_ino));
        if (!slot_ino) {
            uint32_t abs_blk;
            int rc = block_ptr(fs, parent,
                               (uint32_t)(e / DIRENTS_PER_BLOCK), &abs_blk);
            if (rc)
                return rc;
            mem_copy(fs->buf + (e % DIRENTS_PER_BLOCK) * sizeof(dirent_t),
                     &de, sizeof(de));
            return blk_write(fs, abs_blk, fs->buf);
        }
    }
    /* Append. */
    if (parent->size + sizeof(dirent_t) > TUSHIFS_MAX_FILE)
        return TUSHIFS_ERR_NOSPC;
    {
        uint32_t blk_idx = (uint32_t)(entries / DIRENTS_PER_BLOCK);
        uint32_t abs_blk;
        int rc;
        if (parent->size % TUSHIFS_BLOCK_SIZE == 0) {
            int is_new;
            rc = grow_block(fs, parent, blk_idx, &abs_blk, &is_new);
            if (rc)
                return rc;
        } else {
            rc = block_ptr(fs, parent, blk_idx, &abs_blk);
            if (rc)
                return rc;
            if (!abs_blk)
                return TUSHIFS_ERR_CORRUPT;
        }
        rc = blk_read(fs, abs_blk, fs->buf);
        if (rc)
            return rc;
        mem_copy(fs->buf + (entries % DIRENTS_PER_BLOCK) * sizeof(dirent_t),
                 &de, sizeof(de));
        rc = blk_write(fs, abs_blk, fs->buf);
        if (rc)
            return rc;
        parent->size += sizeof(dirent_t);
        return inode_write(fs, parent_ino, parent);
    }
}

/* Zero the named entry. Directory size is unchanged.
 * Clobbers buf (and indirect for huge directories). */
static int dir_remove(tushifs_t *fs, const inode_t *parent,
                      const char *name, uint64_t name_len)
{
    uint64_t entries = parent->size / sizeof(dirent_t);
    uint64_t e;
    for (e = 0; e < entries; e++) {
        dirent_t de;
        uint32_t abs_blk = 0;
        if (e % DIRENTS_PER_BLOCK == 0) {
            int rc = block_ptr(fs, parent,
                               (uint32_t)(e / DIRENTS_PER_BLOCK), &abs_blk);
            if (rc)
                return rc;
            if (!abs_blk)
                return TUSHIFS_ERR_CORRUPT;
            rc = blk_read(fs, abs_blk, fs->buf);
            if (rc)
                return rc;
        }
        mem_copy(&de, fs->buf + (e % DIRENTS_PER_BLOCK) * sizeof(dirent_t),
                 sizeof(de));
        if (de.inode && de.name_len == name_len
            && mem_cmp(de.name, name, name_len) == 0) {
            int rc = block_ptr(fs, parent,
                               (uint32_t)(e / DIRENTS_PER_BLOCK), &abs_blk);
            if (rc)
                return rc;
            mem_set(fs->buf + (e % DIRENTS_PER_BLOCK) * sizeof(dirent_t),
                    0, sizeof(dirent_t));
            return blk_write(fs, abs_blk, fs->buf);
        }
    }
    return TUSHIFS_ERR_NOENT;
}

/* Overwrite the named entry's inode/type in place (rename
 * replace, review M3): one dirent-block write atomically swaps
 * which inode the destination name points at. No dir_add, so
 * no NOSPC after the destination is gone -- the destination
 * is never unlinked first. Clobbers buf/indirect like
 * dir_remove. */
static int dir_replace_entry(tushifs_t *fs, const inode_t *parent,
                             const char *name, uint64_t name_len,
                             uint32_t new_ino, uint8_t new_type)
{
    uint64_t entries = parent->size / sizeof(dirent_t);
    uint64_t e;
    for (e = 0; e < entries; e++) {
        dirent_t de;
        uint32_t abs_blk = 0;
        if (e % DIRENTS_PER_BLOCK == 0) {
            int rc = block_ptr(fs, parent,
                               (uint32_t)(e / DIRENTS_PER_BLOCK),
                               &abs_blk);
            if (rc)
                return rc;
            if (!abs_blk)
                return TUSHIFS_ERR_CORRUPT;
            rc = blk_read(fs, abs_blk, fs->buf);
            if (rc)
                return rc;
        }
        mem_copy(&de, fs->buf + (e % DIRENTS_PER_BLOCK) *
                                 sizeof(dirent_t),
                 sizeof(de));
        if (de.inode && de.name_len == name_len &&
            mem_cmp(de.name, name, name_len) == 0) {
            int rc = block_ptr(fs, parent,
                               (uint32_t)(e / DIRENTS_PER_BLOCK),
                               &abs_blk);
            if (rc)
                return rc;
            de.inode = new_ino;
            de.type = new_type;
            mem_copy(fs->buf + (e % DIRENTS_PER_BLOCK) *
                                   sizeof(dirent_t),
                     &de, sizeof(de));
            return blk_write(fs, abs_blk, fs->buf);
        }
    }
    return TUSHIFS_ERR_NOENT;
}

/* Would dir_add(parent) succeed space-wise? Checked BEFORE any
 * mutation in rename (review M3): a free slot, room to append
 * in the last block, or enough free blocks to grow (data block
 * plus a first indirect block when needed). */
static int dir_add_space(tushifs_t *fs, const inode_t *parent)
{
    uint64_t entries = parent->size / sizeof(dirent_t);
    uint64_t e;
    for (e = 0; e < entries; e++) {
        uint32_t slot_ino;
        if (e % DIRENTS_PER_BLOCK == 0) {
            uint32_t abs_blk;
            int rc = block_ptr(fs, parent,
                               (uint32_t)(e / DIRENTS_PER_BLOCK),
                               &abs_blk);
            if (rc)
                return rc;
            if (!abs_blk)
                return TUSHIFS_ERR_CORRUPT;
            rc = blk_read(fs, abs_blk, fs->buf);
            if (rc)
                return rc;
        }
        mem_copy(&slot_ino,
                 fs->buf + (e % DIRENTS_PER_BLOCK) *
                               sizeof(dirent_t),
                 sizeof(slot_ino));
        if (!slot_ino)
            return 0; /* free slot */
    }
    if (parent->size + sizeof(dirent_t) > TUSHIFS_MAX_FILE)
        return TUSHIFS_ERR_NOSPC;
    if (parent->size % TUSHIFS_BLOCK_SIZE != 0)
        return 0; /* append inside the last block */
    {
        uint32_t blk_idx = (uint32_t)(entries / DIRENTS_PER_BLOCK);
        uint32_t need = 1u + (blk_idx >= TUSHIFS_DIRECT &&
                                      !parent->indirect
                                  ? 1u
                                  : 0u);
        if (fs->free_blocks < need)
            return TUSHIFS_ERR_NOSPC;
    }
    return 0;
}

static int dir_is_empty(tushifs_t *fs, const inode_t *dir, int *empty_out)
{
    uint64_t entries = dir->size / sizeof(dirent_t);
    uint64_t e;
    *empty_out = 1;
    for (e = 0; e < entries; e++) {
        uint32_t slot_ino;
        if (e % DIRENTS_PER_BLOCK == 0) {
            uint32_t abs_blk;
            int rc = block_ptr(fs, dir, (uint32_t)(e / DIRENTS_PER_BLOCK),
                               &abs_blk);
            if (rc)
                return rc;
            if (!abs_blk)
                return TUSHIFS_ERR_CORRUPT;
            rc = blk_read(fs, abs_blk, fs->buf);
            if (rc)
                return rc;
        }
        mem_copy(&slot_ino,
                 fs->buf + (e % DIRENTS_PER_BLOCK) * sizeof(dirent_t),
                 sizeof(slot_ino));
        if (slot_ino) {
            *empty_out = 0;
            return 0;
        }
    }
    return 0;
}

/* ---- format / mount ---- */

/* Format scratch: static, not stack (4 KiB). Safe under the
 * single-threaded, serialized-calls rule. */
static uint8_t format_buf[TUSHIFS_BLOCK_SIZE];

int tushifs_format(blockdev_t *dev)
{
    geometry_t g;
    uint32_t total, b, i;
    inode_t free_inode;
    int rc;
    if (!dev || !dev->read || !dev->write)
        return TUSHIFS_ERR_INVAL;
    total = (uint32_t)(dev->sector_count / 8u);
    if (dev->sector_count / 8u < MIN_BLOCKS
        || dev->sector_count / 8u > MAX_BLOCKS)
        return TUSHIFS_ERR_INVAL;
    compute_geometry(total, &g);

    /* Zero the superblock first: an interrupted format mounts as
     * BLANK, never as a half-written filesystem. */
    mem_set(format_buf, 0, TUSHIFS_BLOCK_SIZE);
    rc = dev_block_write(dev, 0, format_buf);
    if (rc)
        return rc;

    /* Bitmap: all data blocks free, tail bits past data_blocks set. */
    for (b = 0; b < g.bitmap_blocks; b++) {
        mem_set(format_buf, 0, TUSHIFS_BLOCK_SIZE);
        for (i = 0; i < BITS_PER_BITMAP_BLOCK; i++) {
            if (b * BITS_PER_BITMAP_BLOCK + i >= g.data_blocks)
                format_buf[i / 8u] |= (uint8_t)(1u << (i % 8u));
        }
        rc = dev_block_write(dev, 1u + b, format_buf);
        if (rc)
            return rc;
    }

    /* Inode table: free inodes (zero + valid checksum), root = dir. */
    mem_set(&free_inode, 0, sizeof(free_inode));
    free_inode.checksum = inode_checksum(&free_inode);
    for (b = 0; b < g.inode_blocks; b++) {
        for (i = 0; i < INODES_PER_BLOCK; i++)
            mem_copy(format_buf + i * sizeof(inode_t), &free_inode,
                     sizeof(inode_t));
        if (ROOT_INODE / INODES_PER_BLOCK == b) {
            inode_t root;
            mem_set(&root, 0, sizeof(root));
            root.type = INODE_DIR;
            root.perms = 0755;
            root.checksum = inode_checksum(&root);
            mem_copy(format_buf
                     + (ROOT_INODE % INODES_PER_BLOCK) * sizeof(inode_t),
                     &root, sizeof(root));
        }
        rc = dev_block_write(dev, 1u + g.bitmap_blocks + b, format_buf);
        if (rc)
            return rc;
    }

    /* Superblock last. */
    {
        sb_t *sb = (sb_t *)format_buf;
        mem_set(sb, 0, sizeof(*sb));
        mem_copy(sb->magic, SB_MAGIC, 8);
        sb->version = SB_VERSION;
        sb->block_size = TUSHIFS_BLOCK_SIZE;
        sb->total_blocks = g.total_blocks;
        sb->bitmap_start = 1u;
        sb->bitmap_blocks = g.bitmap_blocks;
        sb->inode_start = 1u + g.bitmap_blocks;
        sb->inode_blocks = g.inode_blocks;
        sb->inode_count = g.inode_count;
        sb->data_start = g.data_start;
        sb->data_blocks = g.data_blocks;
        sb->root_inode = ROOT_INODE;
        sb->free_blocks = g.data_blocks;
        sb->checksum = crc_zeroed_field(format_buf, sizeof(sb_t),
                                        offsetof(sb_t, checksum));
        rc = dev_block_write(dev, 0, format_buf);
        if (rc)
            return rc;
    }
    return flush_dev(dev);
}

int tushifs_mount(tushifs_t *fs, blockdev_t *dev)
{
    sb_t sb;
    geometry_t g;
    inode_t root;
    uint32_t b, free_count;
    int rc, blank = 1;
    uint32_t i;
    if (!fs || !dev || !dev->read || !dev->write)
        return TUSHIFS_ERR_INVAL;
    mem_set(fs, 0, sizeof(*fs));
    rc = dev_block_read(dev, 0, fs->buf);
    if (rc)
        return rc;
    for (i = 0; i < TUSHIFS_BLOCK_SIZE; i++)
        if (fs->buf[i])
            blank = 0;
    if (blank) {
        /* BLANK means the WHOLE device is zero, not just block 0:
         * a disk with a zeroed superblock but data after it must
         * never be auto-formatted (M4 review finding 1). Devices
         * outside the supported range are not blank either. */
        uint64_t total = dev->sector_count / 8u;
        if (total < MIN_BLOCKS || total > MAX_BLOCKS)
            return TUSHIFS_ERR_CORRUPT;
        for (uint64_t blk = 1; blk < total; blk++) {
            rc = dev_block_read(dev, (uint32_t)blk, fs->buf);
            if (rc)
                return rc;
            for (i = 0; i < TUSHIFS_BLOCK_SIZE; i++)
                if (fs->buf[i])
                    return TUSHIFS_ERR_CORRUPT;
        }
        return TUSHIFS_ERR_BLANK;
    }
    mem_copy(&sb, fs->buf, sizeof(sb));
    if (mem_cmp(sb.magic, SB_MAGIC, 8) != 0 || sb.version != SB_VERSION
        || sb.block_size != TUSHIFS_BLOCK_SIZE)
        return TUSHIFS_ERR_CORRUPT;
    if (sb.checksum != crc_zeroed_field(fs->buf, sizeof(sb_t),
                                        offsetof(sb_t, checksum)))
        return TUSHIFS_ERR_CORRUPT;
    if (sb.total_blocks < MIN_BLOCKS || sb.total_blocks > MAX_BLOCKS
        || (uint64_t)sb.total_blocks > dev->sector_count / 8u)
        return TUSHIFS_ERR_CORRUPT;
    compute_geometry(sb.total_blocks, &g);
    if (sb.bitmap_start != 1u || sb.bitmap_blocks != g.bitmap_blocks
        || sb.inode_start != 1u + g.bitmap_blocks
        || sb.inode_blocks != g.inode_blocks
        || sb.inode_count != g.inode_count
        || sb.data_start != g.data_start
        || sb.data_blocks != g.data_blocks
        || sb.root_inode != ROOT_INODE
        || sb.free_blocks > sb.data_blocks)
        return TUSHIFS_ERR_CORRUPT;

    fs->dev = dev;
    fs->total_blocks = sb.total_blocks;
    fs->bitmap_start = sb.bitmap_start;
    fs->bitmap_blocks = sb.bitmap_blocks;
    fs->inode_start = sb.inode_start;
    fs->inode_blocks = sb.inode_blocks;
    fs->inode_count = sb.inode_count;
    fs->data_start = sb.data_start;
    fs->data_blocks = sb.data_blocks;
    fs->root_inode = sb.root_inode;
    fs->free_blocks = sb.free_blocks;
    fs->mounted = 1;

    rc = inode_read(fs, fs->root_inode, &root);
    if (rc || root.type != INODE_DIR) {
        fs->mounted = 0;
        fs->dev = NULL;
        return rc ? rc : TUSHIFS_ERR_CORRUPT;
    }
    /* Recount the bitmap; trust it over the stored free_blocks. */
    free_count = 0;
    for (b = 0; b < fs->bitmap_blocks; b++) {
        uint32_t byte_i;
        rc = blk_read(fs, fs->bitmap_start + b, fs->aux);
        if (rc) {
            fs->mounted = 0;
            fs->dev = NULL;
            return rc;
        }
        for (byte_i = 0; byte_i < TUSHIFS_BLOCK_SIZE; byte_i++) {
            uint32_t bit;
            if (fs->aux[byte_i] == 0xFFu)
                continue;
            for (bit = 0; bit < 8u; bit++) {
                uint32_t idx = b * BITS_PER_BITMAP_BLOCK + byte_i * 8u + bit;
                if (idx < fs->data_blocks
                    && !(fs->aux[byte_i] & (uint8_t)(1u << bit)))
                    free_count++;
            }
        }
    }
    fs->free_blocks = free_count;

    /* fsck-lite (M4 review findings 5+10): every block referenced
     * by a used inode must have its bitmap bit set and must not be
     * referenced twice (across inodes too). A zeroed/torn bitmap or
     * crafted shared blocks refuse the mount instead of letting
     * later allocations overwrite live data. */
    {
        static uint8_t seen[MAX_BLOCKS / 8u];
        mem_set(seen, 0, sizeof(seen));
        for (uint32_t ino = 1; ino < fs->inode_count; ino++) {
            inode_t in;
            uint32_t direct[TUSHIFS_DIRECT];
            uint32_t indirect_blk;
            rc = inode_read(fs, ino, &in);
            if (rc)
                goto corrupt;
            if (in.type == 0)
                continue;
            if (in.type < INODE_FILE || in.type > INODE_LINK)
                goto corrupt;
            rc = collect_blocks(fs, &in, direct, &indirect_blk);
            if (rc)
                goto corrupt;
            for (uint32_t k = 0;
                 k < TUSHIFS_DIRECT + TUSHIFS_INDIRECT + 1u; k++) {
                uint32_t blk;
                if (k < TUSHIFS_DIRECT)
                    blk = direct[k];
                else if (k < TUSHIFS_DIRECT + TUSHIFS_INDIRECT)
                    blk = indirect_entry(fs, k - TUSHIFS_DIRECT);
                else
                    blk = indirect_blk;
                if (!blk)
                    continue;
                if (!ptr_valid(fs, blk))
                    goto corrupt;
                uint32_t rel = blk - fs->data_start;
                if (seen[rel / 8u] & (uint8_t)(1u << (rel % 8u)))
                    goto corrupt; /* shared block */
                seen[rel / 8u] |= (uint8_t)(1u << (rel % 8u));
            }
        }
    }
    return 0;
corrupt:
    fs->mounted = 0;
    fs->dev = NULL;
    return TUSHIFS_ERR_CORRUPT;
}

/* ---- public operations ---- */

int tushifs_stat(tushifs_t *fs, const char *path, tushifs_stat_t *out)
{
    uint32_t ino;
    inode_t in;
    int rc = check_mounted(fs);
    if (rc)
        return rc;
    if (!out)
        return TUSHIFS_ERR_INVAL;
    rc = resolve(fs, path, &ino, &in);
    if (rc)
        return rc;
    out->inode = ino;
    out->is_dir = (uint8_t)(in.type == INODE_DIR);
    out->type = in.type;
    out->size = in.size;
    out->perms = in.perms;
    out->owner_uid = in.owner_uid;
    out->owner_gid = in.owner_gid;
    out->generation = in.generation;
    out->atime.sec = in.atime_sec;
    out->atime.nsec = in.atime_nsec;
    out->mtime.sec = in.mtime_sec;
    out->mtime.nsec = in.mtime_nsec;
    out->ctime.sec = in.ctime_sec;
    out->ctime.nsec = in.ctime_nsec;
    return 0;
}

void tushifs_set_clock(tushifs_t *fs,
                       void (*fn)(void *ctx, tushifs_time_t *out),
                       void *ctx)
{
    if (!fs)
        return;
    fs->now_fn = fn;
    fs->now_ctx = ctx;
}

int tushifs_set_times(tushifs_t *fs, const char *path,
                      const tushifs_time_t *atime,
                      const tushifs_time_t *mtime)
{
    uint32_t ino;
    inode_t in;
    int rc = check_mounted(fs);
    if (rc)
        return rc;
    if ((atime && atime->nsec >= 1000000000u) ||
        (mtime && mtime->nsec >= 1000000000u))
        return TUSHIFS_ERR_INVAL;
    rc = resolve(fs, path, &ino, &in);
    if (rc)
        return rc;
    if (atime)
        inode_set_atime(&in, atime);
    if (mtime)
        inode_set_mtime(&in, mtime);
    stamp_ctime(fs, &in); /* ctime is never settable directly */
    rc = inode_write(fs, ino, &in);
    if (rc)
        return rc;
    return finish_mutation(fs);
}

int tushifs_chmod(tushifs_t *fs, const char *path, uint16_t perms)
{
    uint32_t ino;
    inode_t in;
    int rc = check_mounted(fs);
    if (rc)
        return rc;
    rc = resolve(fs, path, &ino, &in);
    if (rc)
        return rc;
    in.perms = (uint16_t)(perms & 07777u); /* M14: sticky etc */
    stamp_ctime(fs, &in);
    rc = inode_write(fs, ino, &in); /* rewrites checksum */
    if (rc)
        return rc;
    return finish_mutation(fs);
}

int tushifs_chown(tushifs_t *fs, const char *path, uint32_t owner_uid,
                  uint32_t owner_gid)
{
    uint32_t ino;
    inode_t in;
    int rc = check_mounted(fs);
    if (rc)
        return rc;
    rc = resolve(fs, path, &ino, &in);
    if (rc)
        return rc;
    in.owner_uid = owner_uid;
    in.owner_gid = owner_gid;
    stamp_ctime(fs, &in);
    rc = inode_write(fs, ino, &in);
    if (rc)
        return rc;
    return finish_mutation(fs);
}

static int create_type(tushifs_t *fs, const char *path, uint8_t type,
                       uint32_t owner_uid, uint32_t owner_gid)
{
    uint32_t parent_ino, child_ino, existing;
    inode_t parent, child;
    char name[TUSHIFS_NAME_MAX + 1u];
    uint64_t name_len;
    uint8_t existing_type;
    int rc = check_mounted(fs);
    if (rc)
        return rc;
    rc = resolve_parent(fs, path, &parent_ino, &parent, name, &name_len);
    if (rc)
        return rc;
    rc = dir_lookup(fs, &parent, name, name_len, &existing, &existing_type);
    if (rc == 0)
        return TUSHIFS_ERR_EXIST;
    if (rc != TUSHIFS_ERR_NOENT)
        return rc;
    rc = inode_alloc(fs, &child_ino);
    if (rc)
        return rc;
    {
        inode_t old;
        rc = inode_read(fs, child_ino, &old);
        if (rc)
            return rc;
        mem_set(&child, 0, sizeof(child));
        child.generation = old.generation; /* survives reuse */
    }
    child.type = type;
    child.perms = type == INODE_DIR ? 0755
                  : type == INODE_LINK ? 0777 : 0644;
    child.owner_uid = owner_uid;
    child.owner_gid = owner_gid;
    {
        tushifs_time_t now;
        if (fs_now(fs, &now)) {
            inode_set_atime(&child, &now);
            inode_set_mtime(&child, &now);
            inode_set_ctime(&child, &now);
        }
    }
    /* Inode on disk before the dirent that names it. */
    rc = inode_write(fs, child_ino, &child);
    if (rc)
        return rc;
    rc = dir_add(fs, parent_ino, &parent, name, name_len, child_ino,
                 child.type);
    if (rc) {
        inode_t zero;
        mem_set(&zero, 0, sizeof(zero));
        (void)inode_write(fs, child_ino, &zero); /* roll back */
        return rc;
    }
    rc = stamp_parent(fs, parent_ino, &parent);
    if (rc)
        return rc;
    return finish_mutation(fs);
}

int tushifs_create_owner_gid(tushifs_t *fs, const char *path, int is_dir,
                             uint32_t owner_uid, uint32_t owner_gid)
{
    return create_type(fs, path, is_dir ? INODE_DIR : INODE_FILE,
                       owner_uid, owner_gid);
}

int tushifs_create_owner(tushifs_t *fs, const char *path, int is_dir,
                         uint32_t owner_uid)
{
    return tushifs_create_owner_gid(fs, path, is_dir, owner_uid, 0);
}

int tushifs_symlink(tushifs_t *fs, const char *path, const char *target,
                    uint32_t owner_uid, uint32_t owner_gid)
{
    uint64_t len, i, wrote = 0;
    int rc = check_mounted(fs);
    if (rc)
        return rc;
    if (!target)
        return TUSHIFS_ERR_INVAL;
    len = str_len(target);
    if (len == 0 || len > TUSHIFS_LINK_MAX)
        return TUSHIFS_ERR_INVAL;
    for (i = 0; i < len; i++) {
        uint8_t ch = (uint8_t)target[i];
        if (ch < 0x20u || ch == 0x7fu)
            return TUSHIFS_ERR_INVAL;
    }
    rc = create_type(fs, path, INODE_LINK, owner_uid, owner_gid);
    if (rc)
        return rc;
    /* Target bytes are the link content. This layer never
     * follows links, so write/read on a link address the
     * target string itself (raw layer; VFS resolves first). */
    rc = tushifs_write(fs, path, 0, target, len, &wrote);
    if (rc || wrote != len) {
        (void)tushifs_unlink(fs, path); /* roll back the name */
        return rc ? rc : TUSHIFS_ERR_IO;
    }
    return 0;
}

int tushifs_readlink(tushifs_t *fs, const char *path, char *buf,
                     uint64_t cap, uint64_t *out_len)
{
    tushifs_stat_t st;
    uint64_t got = 0;
    int rc = check_mounted(fs);
    if (rc)
        return rc;
    if (!buf && cap)
        return TUSHIFS_ERR_INVAL;
    rc = tushifs_stat(fs, path, &st);
    if (rc)
        return rc;
    if (st.type != INODE_LINK)
        return TUSHIFS_ERR_INVAL;
    if (out_len)
        *out_len = st.size;
    if (cap == 0)
        return 0;
    rc = tushifs_read(fs, path, 0, buf,
                      st.size < cap ? st.size : cap, &got);
    if (rc)
        return rc;
    if (got < cap)
        buf[got] = '\0';
    return 0;
}

int tushifs_create(tushifs_t *fs, const char *path, int is_dir)
{
    return tushifs_create_owner(fs, path, is_dir, 0);
}

/* Free an inode and its blocks (generation bumped for fd/cwd
 * identity). Blocks are re-collected and validated here, so
 * callers may clobber fs->indirect before calling. The dirent
 * naming it must already be gone or replaced. */
static int free_inode(tushifs_t *fs, uint32_t ino,
                      const inode_t *target)
{
    uint32_t direct[TUSHIFS_DIRECT];
    uint32_t indirect_blk;
    inode_t zero;
    uint32_t i;
    int rc = collect_blocks(fs, target, direct, &indirect_blk);
    if (rc)
        return rc;
    mem_set(&zero, 0, sizeof(zero));
    zero.generation = target->generation + 1; /* fd identity */
    rc = inode_write(fs, ino, &zero);
    if (rc)
        return rc;
    for (i = 0; i < TUSHIFS_DIRECT; i++)
        if (direct[i]) {
            rc = free_block(fs, direct[i]);
            if (rc)
                return rc;
        }
    for (i = 0; i < TUSHIFS_INDIRECT; i++) {
        uint32_t blk = indirect_entry(fs, i);
        if (blk) {
            rc = free_block(fs, blk);
            if (rc)
                return rc;
        }
    }
    if (indirect_blk) {
        rc = free_block(fs, indirect_blk);
        if (rc)
            return rc;
    }
    return 0;
}

int tushifs_unlink(tushifs_t *fs, const char *path)
{
    uint32_t parent_ino, target_ino, indirect_blk;
    uint32_t direct[TUSHIFS_DIRECT];
    inode_t parent, target;
    char name[TUSHIFS_NAME_MAX + 1u];
    uint64_t name_len;
    uint8_t target_type;
    int rc = check_mounted(fs);
    if (rc)
        return rc;
    rc = resolve_parent(fs, path, &parent_ino, &parent, name, &name_len);
    if (rc)
        return rc;
    rc = dir_lookup(fs, &parent, name, name_len, &target_ino, &target_type);
    if (rc)
        return rc;
    rc = inode_read(fs, target_ino, &target);
    if (rc)
        return rc;
    if (target.type == INODE_FREE || target.type != target_type)
        return TUSHIFS_ERR_CORRUPT;
    if (target.type == INODE_DIR) {
        int empty;
        rc = dir_is_empty(fs, &target, &empty);
        if (rc)
            return rc;
        if (!empty)
            return TUSHIFS_ERR_NOTEMPTY;
    }
    /* Validate every referenced block before mutating anything.
     * Indirect entries stay in fs->indirect from here on; dir_remove
     * and inode_write clobber buf/aux only. */
    rc = collect_blocks(fs, &target, direct, &indirect_blk);
    if (rc)
        return rc;
    /* Dirent first, then the inode, then bitmap bits: a crash leaks,
     * never double-allocates. */
    rc = dir_remove(fs, &parent, name, name_len);
    if (rc)
        return rc;
    rc = free_inode(fs, target_ino, &target);
    if (rc)
        return rc;
    rc = stamp_parent(fs, parent_ino, &parent);
    if (rc)
        return rc;
    return finish_mutation(fs);
}

int tushifs_read(tushifs_t *fs, const char *path, uint64_t off,
                 void *buf, uint64_t len, uint64_t *out_read)
{
    uint32_t ino;
    inode_t in;
    uint64_t done = 0;
    int rc = check_mounted(fs);
    if (out_read)
        *out_read = 0;
    if (rc)
        return rc;
    if (!buf && len)
        return TUSHIFS_ERR_INVAL;
    rc = resolve(fs, path, &ino, &in);
    if (rc)
        return rc;
    if (in.type == INODE_DIR)
        return TUSHIFS_ERR_ISDIR;
    if (off >= in.size)
        return 0;
    len = min_u64(len, in.size - off);
    while (done < len) {
        uint64_t pos = off + done;
        uint32_t idx = (uint32_t)(pos / TUSHIFS_BLOCK_SIZE);
        uint32_t within = (uint32_t)(pos % TUSHIFS_BLOCK_SIZE);
        uint64_t chunk = min_u64(TUSHIFS_BLOCK_SIZE - within, len - done);
        uint32_t abs_blk;
        rc = block_ptr(fs, &in, idx, &abs_blk);
        if (rc)
            break;
        if (!abs_blk) {
            mem_set((uint8_t *)buf + done, 0, chunk); /* hole */
        } else {
            rc = blk_read(fs, abs_blk, fs->buf);
            if (rc)
                break;
            mem_copy((uint8_t *)buf + done, fs->buf + within, chunk);
        }
        done += chunk;
    }
    if (out_read)
        *out_read = done;
    if (done > 0)
        stamp_atime_relatime(fs, ino, &in);
    return rc;
}

int tushifs_write(tushifs_t *fs, const char *path, uint64_t off,
                  const void *buf, uint64_t len, uint64_t *out_written)
{
    uint32_t ino;
    inode_t in;
    uint64_t writable, done = 0;
    int dirty = 0, result = 0;
    int rc = check_mounted(fs);
    if (out_written)
        *out_written = 0;
    if (rc)
        return rc;
    if (!buf && len)
        return TUSHIFS_ERR_INVAL;
    if (off > TUSHIFS_MAX_FILE || len > TUSHIFS_MAX_FILE)
        return TUSHIFS_ERR_INVAL;
    rc = resolve(fs, path, &ino, &in);
    if (rc)
        return rc;
    if (in.type == INODE_DIR)
        return TUSHIFS_ERR_ISDIR;
    if (len == 0)
        return 0;
    writable = min_u64(len, TUSHIFS_MAX_FILE - off);
    if (writable < len)
        result = TUSHIFS_ERR_NOSPC; /* max file size, partial below */
    while (done < writable) {
        uint64_t pos = off + done;
        uint32_t idx = (uint32_t)(pos / TUSHIFS_BLOCK_SIZE);
        uint32_t within = (uint32_t)(pos % TUSHIFS_BLOCK_SIZE);
        uint64_t chunk = min_u64(TUSHIFS_BLOCK_SIZE - within,
                                 writable - done);
        uint32_t abs_blk;
        int is_new;
        rc = grow_block(fs, &in, idx, &abs_blk, &is_new);
        if (rc) {
            result = rc; /* NOSPC: keep what was written */
            break;
        }
        dirty = 1;
        if (chunk < TUSHIFS_BLOCK_SIZE && !is_new) {
            rc = blk_read(fs, abs_blk, fs->buf);
            if (rc) {
                result = rc;
                break;
            }
        } else if (chunk < TUSHIFS_BLOCK_SIZE) {
            mem_set(fs->buf, 0, TUSHIFS_BLOCK_SIZE);
        }
        mem_copy(fs->buf + within, (const uint8_t *)buf + done, chunk);
        rc = blk_write(fs, abs_blk, fs->buf);
        if (rc) {
            result = rc;
            break;
        }
        done += chunk;
    }
    if (off + done > in.size) {
        in.size = off + done;
        dirty = 1;
    }
    /* Data first, then the inode that exposes it — also on partial
     * writes, so written bytes are never lost behind a stale size. */
    if (dirty) {
        if (done > 0)
            stamp_mtime_ctime(fs, &in);
        rc = inode_write(fs, ino, &in);
        if (rc && !result)
            result = rc;
        rc = finish_mutation(fs);
        if (rc && !result)
            result = rc;
    }
    if (out_written)
        *out_written = done;
    return result;
}

int tushifs_truncate(tushifs_t *fs, const char *path, uint64_t size)
{
    uint32_t ino, indirect_blk;
    uint32_t direct[TUSHIFS_DIRECT];
    inode_t in;
    uint32_t new_blocks, i;
    int rc = check_mounted(fs);
    if (rc)
        return rc;
    if (size > TUSHIFS_MAX_FILE)
        return TUSHIFS_ERR_INVAL;
    rc = resolve(fs, path, &ino, &in);
    if (rc)
        return rc;
    if (in.type == INODE_DIR)
        return TUSHIFS_ERR_ISDIR;
    if (size == in.size) {
        /* Like Linux, truncate to the same size still moves
         * mtime/ctime (O_TRUNC on an empty file is observable). */
        stamp_mtime_ctime(fs, &in);
        rc = inode_write(fs, ino, &in);
        if (rc)
            return rc;
        return finish_mutation(fs);
    }
    if (size > in.size) {
        in.size = size; /* holes read as zeros */
        stamp_mtime_ctime(fs, &in);
        rc = inode_write(fs, ino, &in);
        if (rc)
            return rc;
        return finish_mutation(fs);
    }
    /* Shrink: validate all referenced blocks first. Indirect entries
     * stay in fs->indirect; buf/aux are free to clobber. */
    new_blocks = (uint32_t)((size + TUSHIFS_BLOCK_SIZE - 1u)
                            / TUSHIFS_BLOCK_SIZE);
    rc = collect_blocks(fs, &in, direct, &indirect_blk);
    if (rc)
        return rc;
    /* Zero the tail of the last retained block, so a later grow
     * exposes zeros, not stale data. */
    if (size % TUSHIFS_BLOCK_SIZE != 0 && new_blocks > 0) {
        uint32_t last_idx = new_blocks - 1u;
        uint32_t abs_blk = last_idx < TUSHIFS_DIRECT
            ? direct[last_idx]
            : indirect_entry(fs, last_idx - TUSHIFS_DIRECT);
        if (abs_blk) {
            rc = blk_read(fs, abs_blk, fs->aux);
            if (rc)
                return rc;
            mem_set(fs->aux + (size % TUSHIFS_BLOCK_SIZE), 0,
                    TUSHIFS_BLOCK_SIZE - (size % TUSHIFS_BLOCK_SIZE));
            rc = blk_write(fs, abs_blk, fs->aux);
            if (rc)
                return rc;
        }
    }
    /* Prune the indirect block on disk before the inode, so freed
     * entries can never be resurrected by a later grow. */
    if (indirect_blk && new_blocks > TUSHIFS_DIRECT) {
        mem_copy(fs->buf, fs->indirect, TUSHIFS_BLOCK_SIZE);
        for (i = new_blocks - TUSHIFS_DIRECT; i < TUSHIFS_INDIRECT; i++)
            mem_set(fs->buf + i * sizeof(uint32_t), 0, sizeof(uint32_t));
        rc = blk_write(fs, indirect_blk, fs->buf);
        if (rc)
            return rc;
    }
    in.size = size;
    for (i = new_blocks; i < TUSHIFS_DIRECT; i++)
        in.direct[i] = 0;
    if (new_blocks <= TUSHIFS_DIRECT)
        in.indirect = 0;
    stamp_mtime_ctime(fs, &in);
    rc = inode_write(fs, ino, &in);
    if (rc)
        return rc;
    /* Only now clear bitmap bits. */
    for (i = new_blocks; i < TUSHIFS_DIRECT; i++)
        if (direct[i]) {
            rc = free_block(fs, direct[i]);
            if (rc)
                return rc;
        }
    {
        uint32_t first_freed = new_blocks > TUSHIFS_DIRECT
            ? new_blocks - TUSHIFS_DIRECT : 0;
        for (i = first_freed; i < TUSHIFS_INDIRECT; i++) {
            uint32_t blk = indirect_entry(fs, i);
            if (blk) {
                rc = free_block(fs, blk);
                if (rc)
                    return rc;
            }
        }
    }
    if (indirect_blk && new_blocks <= TUSHIFS_DIRECT) {
        rc = free_block(fs, indirect_blk);
        if (rc)
            return rc;
    }
    return finish_mutation(fs);
}

int tushifs_list2(tushifs_t *fs, const char *path,
                  int (*cb)(void *ctx, const char *name, int type,
                            uint64_t size),
                  void *ctx)
{
    uint32_t ino;
    inode_t dir;
    uint64_t entries, e;
    int rc = check_mounted(fs);
    if (rc)
        return rc;
    if (!cb)
        return TUSHIFS_ERR_INVAL;
    rc = resolve(fs, path, &ino, &dir);
    if (rc)
        return rc;
    if (dir.type != INODE_DIR)
        return TUSHIFS_ERR_NOTDIR;
    entries = dir.size / sizeof(dirent_t);
    for (e = 0; e < entries; e++) {
        dirent_t de;
        inode_t child;
        char name[TUSHIFS_NAME_MAX + 1u];
        if (e % DIRENTS_PER_BLOCK == 0) {
            uint32_t abs_blk;
            rc = block_ptr(fs, &dir, (uint32_t)(e / DIRENTS_PER_BLOCK),
                           &abs_blk);
            if (rc)
                return rc;
            if (!abs_blk)
                return TUSHIFS_ERR_CORRUPT;
            rc = blk_read(fs, abs_blk, fs->buf);
            if (rc)
                return rc;
        }
        mem_copy(&de, fs->buf + (e % DIRENTS_PER_BLOCK) * sizeof(dirent_t),
                 sizeof(de));
        if (!de.inode)
            continue;
        if (de.inode >= fs->inode_count || de.name_len == 0
            || de.name_len > TUSHIFS_NAME_MAX
            || (de.type < INODE_FILE || de.type > INODE_LINK)
            || validate_component(de.name, de.name_len) != 0)
            return TUSHIFS_ERR_CORRUPT;
        mem_copy(name, de.name, de.name_len);
        name[de.name_len] = '\0';
        rc = inode_read(fs, de.inode, &child); /* clobbers aux only */
        if (rc)
            return rc;
        if (child.type != de.type)
            return TUSHIFS_ERR_CORRUPT;
        rc = cb(ctx, name, de.type, child.size);
        if (rc)
            return rc;
    }
    stamp_atime_relatime(fs, ino, &dir);
    return 0;
}

struct list1_ctx {
    int (*cb)(void *, const char *, int, uint64_t);
    void *ctx;
};
static int list1_cb(void *ctx, const char *name, int type,
                    uint64_t size)
{
    struct list1_ctx *l = ctx;
    return l->cb(l->ctx, name, type == INODE_DIR, size);
}
int tushifs_list(tushifs_t *fs, const char *path,
                 int (*cb)(void *ctx, const char *name, int is_dir,
                           uint64_t size),
                 void *ctx)
{
    struct list1_ctx l = {cb, ctx};
    if (!cb)
        return TUSHIFS_ERR_INVAL;
    return tushifs_list2(fs, path, list1_cb, &l);
}

uint64_t tushifs_free_blocks(tushifs_t *fs)
{
    return check_mounted(fs) ? 0 : fs->free_blocks;
}

uint64_t tushifs_total_blocks(tushifs_t *fs)
{
    return check_mounted(fs) ? 0 : fs->data_blocks;
}

/* statfs inode accounting (SWARM2 track E): total inodes and
 * how many are free, counted by scanning the inode table for
 * real (inode 0 is the null inode, never counted free).
 * Returns 0 or a negative TUSHIFS_ERR_*. Clobbers fs->aux, so
 * the caller serializes like every other tushifs call. */
int tushifs_inode_counts(tushifs_t *fs, uint64_t *total_out,
                         uint64_t *free_out)
{
    int rc = check_mounted(fs);
    if (rc)
        return rc;
    uint64_t free_count = 0;
    for (uint32_t b = 0; b < fs->inode_blocks; b++) {
        rc = blk_read(fs, fs->inode_start + b, fs->aux);
        if (rc)
            return rc;
        for (uint32_t i = 0; i < INODES_PER_BLOCK; i++) {
            uint32_t ino = b * INODES_PER_BLOCK + i;
            if (ino == 0 || ino >= fs->inode_count)
                continue;
            inode_t in;
            mem_copy(&in, fs->aux + i * sizeof(inode_t),
                     sizeof(inode_t));
            if (in.type == INODE_FREE)
                free_count++;
        }
    }
    if (total_out)
        *total_out = fs->inode_count;
    if (free_out)
        *free_out = free_count;
    return 0;
}

int tushifs_sync(tushifs_t *fs)
{
    int rc = check_mounted(fs);
    if (rc)
        return rc;
    return flush_dev(fs->dev);
}

int tushifs_rename(tushifs_t *fs, const char *old_path,
                   const char *new_path)
{
    uint32_t old_ino, parent_ino, dst_ino;
    inode_t old_inode, parent;
    char name[TUSHIFS_NAME_MAX + 1u];
    uint64_t name_len;
    uint8_t dst_type;
    int rc = check_mounted(fs);
    if (rc)
        return rc;
    if (!old_path || !new_path)
        return TUSHIFS_ERR_INVAL;
    rc = resolve(fs, old_path, &old_ino, &old_inode);
    if (rc)
        return rc;
    if (old_ino == fs->root_inode)
        return TUSHIFS_ERR_INVAL; /* root cannot move */
    /* Same name: success without touching anything (POSIX). */
    {
        uint64_t i = 0;
        while (old_path[i] && old_path[i] == new_path[i])
            i++;
        if (!old_path[i] && !new_path[i])
            return 0;
    }
    /* A directory cannot move into its own subtree. */
    if (old_inode.type == INODE_DIR) {
        uint64_t i = 0;
        while (old_path[i] && old_path[i] == new_path[i])
            i++;
        if (!old_path[i] && new_path[i] == '/')
            return TUSHIFS_ERR_INVAL;
    }
    rc = resolve_parent(fs, new_path, &parent_ino, &parent, name,
                        &name_len);
    if (rc)
        return rc;
    rc = dir_lookup(fs, &parent, name, name_len, &dst_ino, &dst_type);
    if (rc == 0) {
        /* Replace (review M3): never unlink the destination
         * first. Validate the destination, then swap its
         * dirent to the source inode in one block write, drop
         * the old name, and only then free the destination
         * inode. No dir_add is involved, so NOSPC cannot lose
         * the destination; a crash/IO error after the swap
         * leaves both names on the source inode and/or leaks
         * the destination inode -- declared, no journaling. */
        inode_t dst;
        uint32_t direct[TUSHIFS_DIRECT];
        uint32_t indirect_blk;
        rc = inode_read(fs, dst_ino, &dst);
        if (rc)
            return rc;
        if (old_inode.type == INODE_DIR && dst.type != INODE_DIR)
            return TUSHIFS_ERR_NOTDIR;
        if (old_inode.type != INODE_DIR && dst.type == INODE_DIR)
            return TUSHIFS_ERR_ISDIR;
        if (dst.type == INODE_DIR) {
            int empty;
            rc = dir_is_empty(fs, &dst, &empty);
            if (rc)
                return rc;
            if (!empty)
                return TUSHIFS_ERR_NOTEMPTY;
        }
        /* Validate destination blocks before mutating anything. */
        rc = collect_blocks(fs, &dst, direct, &indirect_blk);
        if (rc)
            return rc;
        rc = dir_replace_entry(fs, &parent, name, name_len,
                               old_ino, old_inode.type);
        if (rc)
            return rc; /* destination untouched */
        rc = stamp_parent(fs, parent_ino, &parent);
        if (rc)
            return rc; /* both names exist; declared window */
        {
            uint32_t old_parent_ino;
            inode_t old_parent;
            char old_name[TUSHIFS_NAME_MAX + 1u];
            uint64_t old_name_len;
            rc = resolve_parent(fs, old_path, &old_parent_ino,
                                &old_parent, old_name,
                                &old_name_len);
            if (rc)
                return rc; /* both names exist; declared window */
            rc = dir_remove(fs, &old_parent, old_name,
                            old_name_len);
            if (rc)
                return rc; /* both names exist; declared window */
            rc = stamp_parent(fs, old_parent_ino, &old_parent);
            if (rc)
                return rc; /* destination inode leaked; declared */
        }
        rc = free_inode(fs, dst_ino, &dst);
        if (rc)
            return rc; /* destination inode leaked; declared */
        stamp_ctime(fs, &old_inode); /* moved inode: ctime only */
        rc = inode_write(fs, old_ino, &old_inode);
        if (rc)
            return rc;
        return finish_mutation(fs);
    }
    if (rc != TUSHIFS_ERR_NOENT)
        return rc;
    /* No destination: pre-check dir_add space before mutating
     * anything, then new name first, old name second -- a
     * crash leaves both names, never a lost inode. */
    rc = dir_add_space(fs, &parent);
    if (rc)
        return rc;
    rc = dir_add(fs, parent_ino, &parent, name, name_len, old_ino,
                 old_inode.type);
    if (rc)
        return rc;
    rc = stamp_parent(fs, parent_ino, &parent);
    if (rc)
        return rc; /* both names exist; declared crash window */
    {
        uint32_t old_parent_ino;
        inode_t old_parent;
        char old_name[TUSHIFS_NAME_MAX + 1u];
        uint64_t old_name_len;
        rc = resolve_parent(fs, old_path, &old_parent_ino,
                            &old_parent, old_name, &old_name_len);
        if (rc)
            return rc; /* both names exist; declared crash window */
        rc = dir_remove(fs, &old_parent, old_name, old_name_len);
        if (rc)
            return rc;
        rc = stamp_parent(fs, old_parent_ino, &old_parent);
        if (rc)
            return rc;
    }
    stamp_ctime(fs, &old_inode); /* moved inode: ctime only */
    rc = inode_write(fs, old_ino, &old_inode);
    if (rc)
        return rc;
    return finish_mutation(fs);
}
