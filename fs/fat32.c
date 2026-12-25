/* FAT32 reader/writer for the EFI System Partition (M10).
 * See fat32.h for the contract. Pure: no libc, no malloc. */
#include "fat32.h"

#define FAT_EOC_MIN     0x0FFFFFF8u
#define FAT_EOC         0x0FFFFFFFu
#define FAT_MASK        0x0FFFFFFFu
#define FAT_MIN_CLUSTERS 65525u
#define FAT_MAX_CLUSTERS 0x0FFFFFF3u
#define ATTR_DIRECTORY  0x10u
#define ATTR_ARCHIVE    0x20u
#define ATTR_VOLUME_ID  0x08u
#define ATTR_LFN        0x0Fu
/* 1980-01-01 00:00:00, the FAT epoch: deterministic timestamps. */
#define FAT_TIME        0u
#define FAT_DATE        0x0021u
#define FSINFO_LEAD_SIG  0x41615252u
#define FSINFO_STRUC_SIG 0x61417272u
#define FSINFO_TRAIL_SIG 0xAA550000u
#define FREE_UNKNOWN     0xFFFFFFFFu

static const uint8_t zeros[4096] = { 0 };

/* ---- byte helpers ---- */

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void zero_buf(uint8_t *p, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        p[i] = 0;
}

static void copy_buf(uint8_t *dst, const uint8_t *src, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        dst[i] = src[i];
}

/* ---- device access (sectors relative to the partition) ---- */

static int dev_read(fat32_t *fs, uint32_t rel_sector, uint32_t count,
                    void *buf)
{
    if (fs->dev->read(fs->dev->ctx, fs->start_lba + rel_sector, count,
                      buf) != 0)
        return FAT32_ERR_IO;
    return 0;
}

static int dev_write(fat32_t *fs, uint32_t rel_sector, uint32_t count,
                     const void *buf)
{
    if (fs->dev->write == NULL)
        return FAT32_ERR_IO;
    if (fs->dev->write(fs->dev->ctx, fs->start_lba + rel_sector, count,
                       buf) != 0)
        return FAT32_ERR_IO;
    return 0;
}

static int dev_flush(fat32_t *fs)
{
    if (fs->dev->flush != NULL && fs->dev->flush(fs->dev->ctx) != 0)
        return FAT32_ERR_IO;
    return 0;
}

static int zero_sectors(blockdev_t *dev, uint64_t start_lba,
                        uint64_t rel_sector, uint64_t count)
{
    while (count > 0) {
        uint32_t chunk = count > 8 ? 8 : (uint32_t)count;
        if (dev->write(dev->ctx, start_lba + rel_sector, chunk,
                       zeros) != 0)
            return FAT32_ERR_IO;
        rel_sector += chunk;
        count -= chunk;
    }
    return 0;
}

/* ---- FAT access through the one-sector cache ---- */

static int fat_flush_cache(fat32_t *fs)
{
    uint32_t off;
    int rc;

    if (!fs->fat_buf_dirty)
        return 0;
    off = fs->fat_buf_sector - fs->fat_start;
    rc = dev_write(fs, fs->fat_start + off, 1, fs->fat_buf);
    if (rc != 0)
        return rc;
    if (fs->num_fats > 1) {
        rc = dev_write(fs, fs->fat_start + fs->fat_size + off, 1,
                       fs->fat_buf);
        if (rc != 0)
            return rc;
    }
    fs->fat_buf_dirty = 0;
    return 0;
}

static int fat_cache_load(fat32_t *fs, uint32_t cluster)
{
    uint32_t sector = fs->fat_start + (cluster * 4u) / FAT32_SECTOR_SIZE;
    int rc;

    if (fs->fat_buf_sector == sector)
        return 0;
    rc = fat_flush_cache(fs);
    if (rc != 0)
        return rc;
    rc = dev_read(fs, sector, 1, fs->fat_buf);
    if (rc != 0) {
        fs->fat_buf_sector = ~0u;
        return rc;
    }
    fs->fat_buf_sector = sector;
    return 0;
}

static int fat_get(fat32_t *fs, uint32_t cluster, uint32_t *value_out)
{
    int rc = fat_cache_load(fs, cluster);
    if (rc != 0)
        return rc;
    *value_out = rd32(fs->fat_buf +
                      (cluster * 4u) % FAT32_SECTOR_SIZE) & FAT_MASK;
    return 0;
}

static int fat_set(fat32_t *fs, uint32_t cluster, uint32_t value)
{
    uint8_t *p;
    uint32_t old;
    int rc = fat_cache_load(fs, cluster);

    if (rc != 0)
        return rc;
    p = fs->fat_buf + (cluster * 4u) % FAT32_SECTOR_SIZE;
    old = rd32(p);
    wr32(p, (old & ~FAT_MASK) | (value & FAT_MASK));
    fs->fat_buf_dirty = 1;
    return 0;
}

static int valid_cluster(const fat32_t *fs, uint32_t cluster)
{
    return cluster >= 2 && cluster < fs->cluster_count + 2;
}

static uint32_t cluster_sector(const fat32_t *fs, uint32_t cluster)
{
    return fs->data_start + (cluster - 2) * fs->sectors_per_cluster;
}

/* Walk a chain checking every link; optionally count its clusters. */
static int validate_chain(fat32_t *fs, uint32_t first, uint32_t *count_out)
{
    uint32_t cluster = first;
    uint32_t count = 0;

    if (first == 0) {
        if (count_out != NULL)
            *count_out = 0;
        return 0;
    }
    for (;;) {
        uint32_t next;
        int rc;
        if (!valid_cluster(fs, cluster))
            return FAT32_ERR_CORRUPT;
        count++;
        if (count > fs->cluster_count)
            return FAT32_ERR_CORRUPT; /* loop */
        rc = fat_get(fs, cluster, &next);
        if (rc != 0)
            return rc;
        if (next >= FAT_EOC_MIN)
            break;
        cluster = next;
    }
    if (count_out != NULL)
        *count_out = count;
    return 0;
}

/* Free a whole chain. On a corrupt link the clusters up to it are
 * already freed and FAT32_ERR_CORRUPT is returned. */
static int free_chain(fat32_t *fs, uint32_t first)
{
    uint32_t cluster = first;
    uint32_t steps = 0;

    while (cluster != 0) {
        uint32_t next;
        int rc;
        if (!valid_cluster(fs, cluster))
            return FAT32_ERR_CORRUPT;
        if (++steps > fs->cluster_count)
            return FAT32_ERR_CORRUPT;
        rc = fat_get(fs, cluster, &next);
        if (rc != 0)
            return rc;
        rc = fat_set(fs, cluster, 0);
        if (rc != 0)
            return rc;
        if (fs->free_clusters != FREE_UNKNOWN &&
            fs->free_clusters < fs->cluster_count)
            fs->free_clusters++;
        if (next >= FAT_EOC_MIN)
            break;
        cluster = next;
    }
    return 0;
}

/* Allocate a chain of n clusters (n >= 1), first-fit from the hint.
 * On NOSPC any partially built chain is freed again. */
static int alloc_chain(fat32_t *fs, uint32_t n, uint32_t *first_out)
{
    uint32_t first = 0, prev = 0, got = 0, i;
    uint32_t start = fs->next_free_hint;

    if (fs->free_clusters != FREE_UNKNOWN && fs->free_clusters < n)
        return FAT32_ERR_NOSPC;
    if (!valid_cluster(fs, start))
        start = 2;
    for (i = 0; i < fs->cluster_count && got < n; i++) {
        uint32_t cluster = 2 + (start - 2 + i) % fs->cluster_count;
        uint32_t value;
        int rc = fat_get(fs, cluster, &value);
        if (rc != 0) {
            if (first != 0)
                (void)free_chain(fs, first);
            return rc;
        }
        if (value != 0)
            continue;
        rc = fat_set(fs, cluster, FAT_EOC);
        if (rc == 0 && prev != 0)
            rc = fat_set(fs, prev, cluster);
        if (rc != 0) {
            if (first != 0)
                (void)free_chain(fs, first);
            return rc;
        }
        if (first == 0)
            first = cluster;
        prev = cluster;
        got++;
        if (fs->free_clusters != FREE_UNKNOWN && fs->free_clusters > 0)
            fs->free_clusters--;
    }
    if (got < n) {
        if (first != 0)
            (void)free_chain(fs, first);
        return FAT32_ERR_NOSPC;
    }
    fs->next_free_hint = prev + 1;
    if (!valid_cluster(fs, fs->next_free_hint))
        fs->next_free_hint = 2;
    *first_out = first;
    return 0;
}

static int zero_cluster(fat32_t *fs, uint32_t cluster)
{
    return zero_sectors(fs->dev, fs->start_lba, cluster_sector(fs, cluster),
                        fs->sectors_per_cluster);
}

/* ---- FSInfo / sync ---- */

static int fsinfo_update_one(fat32_t *fs, uint32_t sector)
{
    int rc = dev_read(fs, sector, 1, fs->aux);
    if (rc != 0)
        return rc;
    if (rd32(fs->aux) != FSINFO_LEAD_SIG ||
        rd32(fs->aux + 484) != FSINFO_STRUC_SIG ||
        rd32(fs->aux + 508) != FSINFO_TRAIL_SIG)
        return 0; /* not an FSInfo sector: leave it alone */
    wr32(fs->aux + 488, fs->free_clusters);
    wr32(fs->aux + 492, valid_cluster(fs, fs->next_free_hint)
                            ? fs->next_free_hint : FREE_UNKNOWN);
    return dev_write(fs, sector, 1, fs->aux);
}

static int sync_all(fat32_t *fs)
{
    int rc = fat_flush_cache(fs);
    if (rc != 0)
        return rc;
    if (fs->fsinfo_sector != 0xFFFFu) {
        rc = fsinfo_update_one(fs, fs->fsinfo_sector);
        if (rc != 0)
            return rc;
        /* Backup FSInfo conventionally follows the backup boot
         * sector (6); only touched if its signatures check out. */
        if (fs->fsinfo_sector == 1 && fs->fat_start > 7) {
            rc = fsinfo_update_one(fs, 7);
            if (rc != 0)
                return rc;
        }
    }
    return dev_flush(fs);
}

int fat32_flush(fat32_t *fs)
{
    if (fs == NULL || !fs->mounted)
        return FAT32_ERR_INVAL;
    return sync_all(fs);
}

/* ---- 8.3 names and paths ---- */

static int name_char_ok(uint8_t c, uint8_t *upper_out)
{
    if (c >= 'a' && c <= 'z')
        c = (uint8_t)(c - 'a' + 'A');
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
        c == '-' || c == '$' || c == '~') {
        *upper_out = c;
        return 1;
    }
    return 0;
}

static int is_reserved_name(const uint8_t name11[11])
{
    static const char *const reserved[] = {
        "CON     ", "PRN     ", "AUX     ", "NUL     ",
        "COM1    ", "COM2    ", "COM3    ", "COM4    ", "COM5    ",
        "COM6    ", "COM7    ", "COM8    ", "COM9    ",
        "LPT1    ", "LPT2    ", "LPT3    ", "LPT4    ", "LPT5    ",
        "LPT6    ", "LPT7    ", "LPT8    ", "LPT9    "
    };
    uint32_t i, j;
    for (i = 0; i < sizeof(reserved) / sizeof(reserved[0]); i++) {
        int same = 1;
        for (j = 0; j < 8; j++) {
            if (name11[j] != (uint8_t)reserved[i][j]) {
                same = 0;
                break;
            }
        }
        if (same)
            return 1;
    }
    return 0;
}

/* One path component [comp, comp+len) -> 11-byte space-padded name. */
static int component_to_83(const char *comp, uint32_t len,
                           uint8_t name11[11])
{
    uint32_t i, dot = len, name_len, ext_len;

    for (i = 0; i < len; i++) {
        if (comp[i] == '.') {
            if (dot != len)
                return FAT32_ERR_NAME; /* second dot */
            dot = i;
        }
    }
    name_len = dot;
    ext_len = (dot == len) ? 0 : len - dot - 1;
    if (name_len < 1 || name_len > 8 || ext_len > 3 ||
        (dot != len && ext_len == 0))
        return FAT32_ERR_NAME;
    for (i = 0; i < 11; i++)
        name11[i] = ' ';
    for (i = 0; i < name_len; i++) {
        if (!name_char_ok((uint8_t)comp[i], &name11[i]))
            return FAT32_ERR_NAME;
    }
    for (i = 0; i < ext_len; i++) {
        if (!name_char_ok((uint8_t)comp[dot + 1 + i], &name11[8 + i]))
            return FAT32_ERR_NAME;
    }
    if (is_reserved_name(name11))
        return FAT32_ERR_NAME;
    return 0;
}

/* Parse an absolute path into 8.3 components. "/" yields depth 0. */
static int parse_path(const char *path, uint8_t names[][11],
                      uint32_t *depth_out)
{
    uint32_t depth = 0;
    const char *p = path;

    if (path == NULL || path[0] != '/')
        return FAT32_ERR_INVAL;
    if (path[1] == '\0') {
        *depth_out = 0;
        return 0;
    }
    while (*p != '\0') {
        const char *start;
        uint32_t len;
        int rc;
        p++; /* skip '/' */
        start = p;
        while (*p != '\0' && *p != '/')
            p++;
        len = (uint32_t)(p - start);
        if (len == 0)
            return FAT32_ERR_INVAL; /* "//" or trailing '/' */
        if (depth >= FAT32_MAX_DEPTH)
            return FAT32_ERR_INVAL;
        rc = component_to_83(start, len, names[depth]);
        if (rc != 0)
            return rc;
        depth++;
    }
    *depth_out = depth;
    return 0;
}

/* ---- directories ---- */

typedef struct {
    int found;
    uint32_t sector;        /* entry location, relative sector */
    uint32_t index;         /* entry index within the sector */
    uint32_t first_cluster;
    uint32_t size;
    uint8_t attr;
    int has_free;           /* a reusable slot was seen */
    uint32_t free_sector;
    uint32_t free_index;
    int free_is_end;        /* slot held the 0x00 end marker */
    uint32_t last_cluster;  /* last cluster of the directory chain */
} dir_lookup_t;

static int dir_lookup(fat32_t *fs, uint32_t dir_cluster,
                      const uint8_t name11[11], dir_lookup_t *out)
{
    uint32_t cluster = dir_cluster;
    uint32_t steps = 0;

    zero_buf((uint8_t *)out, sizeof(*out));
    for (;;) {
        uint32_t s, next;
        int rc;
        if (!valid_cluster(fs, cluster))
            return FAT32_ERR_CORRUPT;
        if (++steps > fs->cluster_count)
            return FAT32_ERR_CORRUPT;
        out->last_cluster = cluster;
        for (s = 0; s < fs->sectors_per_cluster; s++) {
            uint32_t sector = cluster_sector(fs, cluster) + s;
            uint32_t e;
            rc = dev_read(fs, sector, 1, fs->sec);
            if (rc != 0)
                return rc;
            for (e = 0; e < FAT32_SECTOR_SIZE / 32u; e++) {
                const uint8_t *ent = fs->sec + e * 32u;
                if (ent[0] == 0x00) {
                    if (!out->has_free) {
                        out->has_free = 1;
                        out->free_sector = sector;
                        out->free_index = e;
                        out->free_is_end = 1;
                    }
                    return 0; /* rest of the directory is unused */
                }
                if (ent[0] == 0xE5) {
                    if (!out->has_free) {
                        out->has_free = 1;
                        out->free_sector = sector;
                        out->free_index = e;
                        out->free_is_end = 0;
                    }
                    continue;
                }
                if ((ent[11] & 0x3Fu) == ATTR_LFN)
                    continue; /* long-name entry: not ours */
                if (ent[11] & ATTR_VOLUME_ID)
                    continue; /* volume label */
                {
                    uint32_t i;
                    int same = 1;
                    for (i = 0; i < 11; i++) {
                        if (ent[i] != name11[i]) {
                            same = 0;
                            break;
                        }
                    }
                    if (!same)
                        continue;
                }
                out->found = 1;
                out->sector = sector;
                out->index = e;
                out->attr = ent[11];
                out->first_cluster =
                    ((uint32_t)rd16(ent + 20) << 16) | rd16(ent + 26);
                out->size = rd32(ent + 28);
                return 0;
            }
        }
        rc = fat_get(fs, cluster, &next);
        if (rc != 0)
            return rc;
        if (next >= FAT_EOC_MIN)
            return 0;
        cluster = next;
    }
}

static void fill_entry(uint8_t *ent, const uint8_t name11[11], uint8_t attr,
                       uint32_t first_cluster, uint32_t size)
{
    zero_buf(ent, 32);
    copy_buf(ent, name11, 11);
    ent[11] = attr;
    wr16(ent + 14, FAT_TIME);
    wr16(ent + 16, FAT_DATE);
    wr16(ent + 18, FAT_DATE);
    wr16(ent + 20, (uint16_t)(first_cluster >> 16));
    wr16(ent + 22, FAT_TIME);
    wr16(ent + 24, FAT_DATE);
    wr16(ent + 26, (uint16_t)first_cluster);
    wr32(ent + 28, size);
}

/* Create an entry in a directory. The caller has verified via
 * dir_lookup that the name is absent; `look` is that lookup result
 * (its free slot / last cluster are reused). Extends the directory
 * chain when full. */
static int dir_create_entry(fat32_t *fs, const dir_lookup_t *look,
                            const uint8_t name11[11], uint8_t attr,
                            uint32_t first_cluster, uint32_t size)
{
    uint32_t sector, index;
    int is_end = 0;
    int rc;

    if (look->has_free) {
        sector = look->free_sector;
        index = look->free_index;
        is_end = look->free_is_end;
    } else {
        uint32_t new_cluster;
        rc = alloc_chain(fs, 1, &new_cluster);
        if (rc != 0)
            return rc;
        rc = zero_cluster(fs, new_cluster);
        if (rc == 0)
            rc = fat_set(fs, look->last_cluster, new_cluster);
        if (rc != 0) {
            (void)free_chain(fs, new_cluster);
            return rc;
        }
        sector = cluster_sector(fs, new_cluster);
        index = 0;
        is_end = 1;
    }
    rc = dev_read(fs, sector, 1, fs->sec);
    if (rc != 0)
        return rc;
    if (is_end) {
        /* Keep the end-of-directory invariant behind our entry. */
        uint32_t i;
        for (i = (index + 1) * 32u; i < FAT32_SECTOR_SIZE; i++)
            fs->sec[i] = 0;
    }
    fill_entry(fs->sec + index * 32u, name11, attr, first_cluster, size);
    return dev_write(fs, sector, 1, fs->sec);
}

/* Repoint an existing entry at a new chain/size. */
static int dir_update_entry(fat32_t *fs, uint32_t sector, uint32_t index,
                            uint32_t first_cluster, uint32_t size)
{
    uint8_t *ent;
    int rc = dev_read(fs, sector, 1, fs->sec);
    if (rc != 0)
        return rc;
    ent = fs->sec + index * 32u;
    wr16(ent + 20, (uint16_t)(first_cluster >> 16));
    wr16(ent + 22, FAT_TIME);
    wr16(ent + 24, FAT_DATE);
    wr16(ent + 26, (uint16_t)first_cluster);
    wr32(ent + 28, size);
    return dev_write(fs, sector, 1, fs->sec);
}

/* Walk/create the parent directories names[0..count). */
static int ensure_dirs(fat32_t *fs, uint8_t names[][11], uint32_t count,
                       int create, uint32_t *dir_cluster_out)
{
    uint32_t dir = fs->root_cluster;
    uint32_t i;

    for (i = 0; i < count; i++) {
        dir_lookup_t look;
        int rc = dir_lookup(fs, dir, names[i], &look);
        if (rc != 0)
            return rc;
        if (look.found) {
            if (!(look.attr & ATTR_DIRECTORY))
                return FAT32_ERR_NOTDIR;
            if (!valid_cluster(fs, look.first_cluster))
                return FAT32_ERR_CORRUPT;
            dir = look.first_cluster;
            continue;
        }
        if (!create)
            return FAT32_ERR_NOENT;
        {
            uint32_t new_cluster;
            static const uint8_t dot[11] = {
                '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '
            };
            static const uint8_t dotdot[11] = {
                '.', '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '
            };
            rc = alloc_chain(fs, 1, &new_cluster);
            if (rc != 0)
                return rc;
            rc = zero_cluster(fs, new_cluster);
            if (rc == 0) {
                zero_buf(fs->aux, FAT32_SECTOR_SIZE);
                fill_entry(fs->aux, dot, ATTR_DIRECTORY, new_cluster, 0);
                /* ".." to the root directory is stored as cluster 0
                 * (Microsoft FAT spec); other parents by number. */
                fill_entry(fs->aux + 32, dotdot, ATTR_DIRECTORY,
                           dir == fs->root_cluster ? 0 : dir, 0);
                rc = dev_write(fs, cluster_sector(fs, new_cluster), 1,
                               fs->aux);
            }
            if (rc == 0)
                rc = dir_create_entry(fs, &look, names[i],
                                      ATTR_DIRECTORY, new_cluster, 0);
            if (rc != 0) {
                (void)free_chain(fs, new_cluster);
                return rc;
            }
            dir = new_cluster;
        }
    }
    *dir_cluster_out = dir;
    return 0;
}

static int find_entry(fat32_t *fs, const char *path, dir_lookup_t *out)
{
    uint8_t names[FAT32_MAX_DEPTH][11];
    uint32_t depth, dir;
    int rc = parse_path(path, names, &depth);

    if (rc != 0)
        return rc;
    if (depth == 0)
        return FAT32_ERR_ISDIR;
    rc = ensure_dirs(fs, names, depth - 1, 0, &dir);
    if (rc != 0)
        return rc;
    rc = dir_lookup(fs, dir, names[depth - 1], out);
    if (rc != 0)
        return rc;
    if (!out->found)
        return FAT32_ERR_NOENT;
    return 0;
}

/* ---- public file operations ---- */

int fat32_write_file(fat32_t *fs, const char *path, const uint8_t *data,
                     uint64_t len)
{
    uint8_t names[FAT32_MAX_DEPTH][11];
    uint32_t depth, dir, cluster_bytes, need, first = 0;
    dir_lookup_t look;
    int rc;

    if (fs == NULL || !fs->mounted || (len > 0 && data == NULL) ||
        len > 0xFFFFFFFFu)
        return FAT32_ERR_INVAL;
    rc = parse_path(path, names, &depth);
    if (rc != 0)
        return rc;
    if (depth == 0)
        return FAT32_ERR_ISDIR;
    rc = ensure_dirs(fs, names, depth - 1, 1, &dir);
    if (rc != 0)
        return rc;
    rc = dir_lookup(fs, dir, names[depth - 1], &look);
    if (rc != 0)
        return rc;
    if (look.found && (look.attr & ATTR_DIRECTORY))
        return FAT32_ERR_ISDIR;
    if (look.found) {
        /* Refuse to touch a file whose old chain is already corrupt,
         * before allocating anything. */
        rc = validate_chain(fs, look.first_cluster, NULL);
        if (rc != 0)
            return rc;
    }

    cluster_bytes = (uint32_t)fs->sectors_per_cluster * FAT32_SECTOR_SIZE;
    need = (uint32_t)((len + cluster_bytes - 1) / cluster_bytes);
    if (need > 0) {
        uint32_t cluster;
        uint64_t done = 0;
        rc = alloc_chain(fs, need, &first);
        if (rc != 0)
            return rc;
        cluster = first;
        while (done < len) {
            uint32_t chunk = (uint32_t)((len - done > cluster_bytes)
                                            ? cluster_bytes
                                            : (len - done));
            uint32_t sector = cluster_sector(fs, cluster);
            uint32_t full_sectors = chunk / FAT32_SECTOR_SIZE;
            uint32_t tail = chunk % FAT32_SECTOR_SIZE;
            if (full_sectors > 0) {
                rc = dev_write(fs, sector, full_sectors, data + done);
                if (rc != 0)
                    goto fail_new_chain;
            }
            if (tail > 0) {
                zero_buf(fs->sec, FAT32_SECTOR_SIZE);
                copy_buf(fs->sec, data + done + full_sectors * 512u, tail);
                rc = dev_write(fs, sector + full_sectors, 1, fs->sec);
                if (rc != 0)
                    goto fail_new_chain;
            }
            done += chunk;
            if (done < len) {
                rc = fat_get(fs, cluster, &cluster);
                if (rc != 0)
                    goto fail_new_chain;
            }
        }
        rc = fat_flush_cache(fs);
        if (rc != 0)
            goto fail_new_chain;
    }

    /* Point of no return: repoint/create the entry, then free the
     * old chain. The old file stays readable until this moment. */
    if (look.found)
        rc = dir_update_entry(fs, look.sector, look.index, first,
                              (uint32_t)len);
    else
        rc = dir_create_entry(fs, &look, names[depth - 1], ATTR_ARCHIVE,
                              first, (uint32_t)len);
    if (rc != 0)
        goto fail_new_chain;
    if (look.found && look.first_cluster != 0) {
        rc = free_chain(fs, look.first_cluster);
        if (rc != 0)
            return rc; /* new file is in place; old chain may leak */
    }
    return sync_all(fs);

fail_new_chain:
    if (first != 0)
        (void)free_chain(fs, first);
    (void)fat_flush_cache(fs);
    return rc;
}

int fat32_read_file(fat32_t *fs, const char *path, uint8_t *buf,
                    uint64_t cap, uint64_t *len_out)
{
    dir_lookup_t look;
    uint32_t cluster, cluster_bytes;
    uint64_t done = 0;
    int rc;

    if (fs == NULL || !fs->mounted)
        return FAT32_ERR_INVAL;
    rc = find_entry(fs, path, &look);
    if (rc != 0)
        return rc;
    if (look.attr & ATTR_DIRECTORY)
        return FAT32_ERR_ISDIR;
    if (len_out != NULL)
        *len_out = look.size;
    if (cap < look.size)
        return FAT32_ERR_TOOSMALL;
    if (look.size > 0 && buf == NULL)
        return FAT32_ERR_INVAL;

    cluster_bytes = (uint32_t)fs->sectors_per_cluster * FAT32_SECTOR_SIZE;
    cluster = look.first_cluster;
    while (done < look.size) {
        uint32_t chunk = (uint32_t)(((uint64_t)look.size - done >
                                     cluster_bytes)
                                        ? cluster_bytes
                                        : ((uint64_t)look.size - done));
        uint32_t sector, full_sectors, tail;
        if (!valid_cluster(fs, cluster))
            return FAT32_ERR_CORRUPT;
        sector = cluster_sector(fs, cluster);
        full_sectors = chunk / FAT32_SECTOR_SIZE;
        tail = chunk % FAT32_SECTOR_SIZE;
        if (full_sectors > 0) {
            rc = dev_read(fs, sector, full_sectors, buf + done);
            if (rc != 0)
                return rc;
        }
        if (tail > 0) {
            rc = dev_read(fs, sector + full_sectors, 1, fs->sec);
            if (rc != 0)
                return rc;
            copy_buf(buf + done + full_sectors * 512u, fs->sec, tail);
        }
        done += chunk;
        if (done < look.size) {
            rc = fat_get(fs, cluster, &cluster);
            if (rc != 0)
                return rc;
            if (cluster >= FAT_EOC_MIN)
                return FAT32_ERR_CORRUPT; /* chain shorter than size */
        }
    }
    return 0;
}

int fat32_file_size(fat32_t *fs, const char *path, uint64_t *size_out)
{
    dir_lookup_t look;
    int rc;

    if (fs == NULL || !fs->mounted || size_out == NULL)
        return FAT32_ERR_INVAL;
    rc = find_entry(fs, path, &look);
    if (rc != 0)
        return rc;
    if (look.attr & ATTR_DIRECTORY)
        return FAT32_ERR_ISDIR;
    *size_out = look.size;
    return 0;
}

/* ---- mount ---- */

int fat32_mount(fat32_t *fs, blockdev_t *dev, uint64_t start_lba)
{
    uint32_t spc, reserved, nfats, root_entries, total, fat_size;
    uint32_t data_start, clusters, root_cluster, fsinfo, ext_flags;
    int rc;

    if (fs == NULL || dev == NULL || dev->read == NULL)
        return FAT32_ERR_INVAL;
    zero_buf((uint8_t *)fs, sizeof(*fs));
    fs->fat_buf_sector = ~0u;
    fs->free_clusters = FREE_UNKNOWN;
    fs->next_free_hint = 2;

    if (start_lba >= dev->sector_count)
        return FAT32_ERR_INVAL;
    /* Read the boot sector through a temporary fat32_t view. */
    fs->dev = dev;
    fs->start_lba = start_lba;
    rc = dev_read(fs, 0, 1, fs->sec);
    if (rc != 0)
        return rc;
    if (fs->sec[510] != 0x55 || fs->sec[511] != 0xAA)
        return FAT32_ERR_CORRUPT;
    if (rd16(fs->sec + 11) != FAT32_SECTOR_SIZE)
        return rd16(fs->sec + 11) == 0 ? FAT32_ERR_CORRUPT
                                       : FAT32_ERR_UNSUPP;
    spc = fs->sec[13];
    if (spc == 0 || spc > 128 || (spc & (spc - 1)) != 0)
        return FAT32_ERR_CORRUPT;
    reserved = rd16(fs->sec + 14);
    nfats = fs->sec[16];
    root_entries = rd16(fs->sec + 17);
    total = rd16(fs->sec + 19);
    if (total == 0)
        total = rd32(fs->sec + 32);
    if (rd16(fs->sec + 22) != 0)
        return FAT32_ERR_CORRUPT; /* FAT12/16 layout, not FAT32 */
    fat_size = rd32(fs->sec + 36);
    ext_flags = rd16(fs->sec + 40);
    root_cluster = rd32(fs->sec + 44);
    fsinfo = rd16(fs->sec + 48);

    if (reserved == 0 || total == 0 || fat_size == 0 ||
        root_entries != 0)
        return FAT32_ERR_CORRUPT;
    if (nfats == 0)
        return FAT32_ERR_CORRUPT;
    if (nfats > 2)
        return FAT32_ERR_UNSUPP;
    if (ext_flags & 0x0080u)
        return FAT32_ERR_UNSUPP; /* FAT mirroring disabled */
    if ((ext_flags & 0x000Fu) != 0)
        return FAT32_ERR_UNSUPP; /* active FAT is not #1 */
    if (fsinfo != 0xFFFFu && fsinfo >= reserved)
        return FAT32_ERR_CORRUPT;
    {
        /* 64-bit: crafted fat_size must not overflow data_start,
         * and the FAT must actually cover every cluster, else
         * fat_get/fat_set walk outside the FAT (review M9/M10). */
        uint64_t ds = (uint64_t)reserved + (uint64_t)nfats * fat_size;
        if (ds >= total)
            return FAT32_ERR_CORRUPT;
        data_start = (uint32_t)ds;
    }
    clusters = (total - data_start) / spc;
    if (clusters == 0 || clusters > FAT_MAX_CLUSTERS)
        return FAT32_ERR_CORRUPT;
    if ((uint64_t)fat_size * 512u < ((uint64_t)clusters + 2u) * 4u)
        return FAT32_ERR_CORRUPT; /* FAT too small for cluster count */
    if (root_cluster < 2 || root_cluster >= clusters + 2)
        return FAT32_ERR_CORRUPT;
    if (start_lba + total > dev->sector_count ||
        start_lba + total < start_lba)
        return FAT32_ERR_CORRUPT; /* volume extends past the device */

    fs->total_sectors = total;
    fs->fat_start = reserved;
    fs->fat_size = fat_size;
    fs->data_start = data_start;
    fs->cluster_count = clusters;
    fs->root_cluster = root_cluster;
    fs->fsinfo_sector = fsinfo;
    fs->sectors_per_cluster = (uint8_t)spc;
    fs->num_fats = (uint8_t)nfats;

    if (fsinfo != 0xFFFFu &&
        dev_read(fs, fsinfo, 1, fs->aux) == 0 &&
        rd32(fs->aux) == FSINFO_LEAD_SIG &&
        rd32(fs->aux + 484) == FSINFO_STRUC_SIG &&
        rd32(fs->aux + 508) == FSINFO_TRAIL_SIG) {
        uint32_t free_count = rd32(fs->aux + 488);
        uint32_t hint = rd32(fs->aux + 492);
        if (free_count <= clusters)
            fs->free_clusters = free_count;
        if (hint >= 2 && hint < clusters + 2)
            fs->next_free_hint = hint;
    }
    fs->mounted = 1;
    return 0;
}

/* ---- format ---- */

static int label_to_11(const char *label, uint8_t label11[11])
{
    uint32_t i, len = 0;

    if (label == NULL)
        label = "TUSHI ESP";
    while (label[len] != '\0') {
        len++;
        if (len > FAT32_LABEL_MAX)
            return FAT32_ERR_NAME;
    }
    if (len == 0 || label[0] == ' ')
        return FAT32_ERR_NAME;
    for (i = 0; i < 11; i++)
        label11[i] = ' ';
    for (i = 0; i < len; i++) {
        uint8_t c = (uint8_t)label[i];
        if (c >= 'a' && c <= 'z')
            c = (uint8_t)(c - 'a' + 'A');
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == ' ' || c == '_' || c == '-'))
            return FAT32_ERR_NAME;
        label11[i] = c;
    }
    return 0;
}

int fat32_format(blockdev_t *dev, uint64_t start_lba,
                 uint64_t sector_count, const char *label)
{
    uint8_t label11[11];
    uint8_t boot[FAT32_SECTOR_SIZE];
    uint8_t sector[FAT32_SECTOR_SIZE];
    uint32_t spc, fat_size = 0, clusters = 0, data_start;
    uint32_t volume_id, i;
    int rc;

    if (dev == NULL || dev->write == NULL || sector_count == 0 ||
        sector_count > 0xFFFFFFFFu || start_lba > 0xFFFFFFFFu ||
        start_lba + sector_count > dev->sector_count ||
        start_lba + sector_count < start_lba)
        return FAT32_ERR_INVAL;
    rc = label_to_11(label, label11);
    if (rc != 0)
        return rc;

    if (sector_count <= 262144u)        /* <= 128 MiB */
        spc = 1;
    else if (sector_count <= 2097152u)  /* <= 1 GiB */
        spc = 2;
    else if (sector_count <= 16777216u) /* <= 8 GiB */
        spc = 8;
    else if (sector_count <= 67108864u) /* <= 32 GiB */
        spc = 16;
    else
        spc = 32;

    /* Smallest FAT size whose entries cover every cluster. (Naive
     * fixed-point iteration oscillates by one sector here: shrinking
     * the FAT grows the cluster count past the smaller FAT's
     * capacity, which mtools rightly rejects.) Start from an upper
     * bound and walk down while the smaller FAT still covers the
     * cluster count it implies. */
    fat_size = (uint32_t)(((sector_count / spc + 2) * 4u + 511u) / 512u);
    while (fat_size > 1) {
        uint32_t candidate = fat_size - 1;
        uint64_t data_sectors;
        uint32_t candidate_clusters;
        if (sector_count <= 32u + 2u * (uint64_t)candidate)
            break;
        data_sectors = sector_count - 32u - 2u * (uint64_t)candidate;
        candidate_clusters = (uint32_t)(data_sectors / spc);
        if ((uint64_t)candidate * (FAT32_SECTOR_SIZE / 4u) <
            (uint64_t)candidate_clusters + 2)
            break;
        fat_size = candidate;
    }
    if (sector_count <= 32u + 2u * (uint64_t)fat_size)
        return FAT32_ERR_INVAL;
    clusters = (uint32_t)((sector_count - 32u - 2u * (uint64_t)fat_size) /
                          spc);
    if (clusters < FAT_MIN_CLUSTERS || clusters > FAT_MAX_CLUSTERS)
        return FAT32_ERR_INVAL;
    data_start = 32u + 2u * fat_size;

    /* Deterministic volume ID: FNV-1a over label + geometry. */
    volume_id = 2166136261u;
    for (i = 0; i < 11; i++)
        volume_id = (volume_id ^ label11[i]) * 16777619u;
    for (i = 0; i < 4; i++)
        volume_id = (volume_id ^ (uint8_t)(sector_count >> (i * 8))) *
                    16777619u;
    for (i = 0; i < 4; i++)
        volume_id = (volume_id ^ (uint8_t)(start_lba >> (i * 8))) *
                    16777619u;

    zero_buf(boot, sizeof(boot));
    boot[0] = 0xEB; boot[1] = 0x58; boot[2] = 0x90; /* jump */
    copy_buf(boot + 3, (const uint8_t *)"TUSHI   ", 8);
    wr16(boot + 11, FAT32_SECTOR_SIZE);
    boot[13] = (uint8_t)spc;
    wr16(boot + 14, 32);              /* reserved sectors */
    boot[16] = 2;                     /* FATs */
    wr16(boot + 17, 0);               /* root entries (FAT32: 0) */
    wr16(boot + 19, 0);               /* total16 */
    boot[21] = 0xF8;                  /* media: fixed disk */
    wr16(boot + 22, 0);               /* fat size 16 */
    wr16(boot + 24, 63);              /* sectors/track (geometry filler) */
    wr16(boot + 26, 255);             /* heads */
    wr32(boot + 28, (uint32_t)start_lba); /* hidden sectors */
    wr32(boot + 32, (uint32_t)sector_count);
    wr32(boot + 36, fat_size);
    wr16(boot + 40, 0);               /* ext flags: mirrored, FAT #1 */
    wr16(boot + 42, 0);               /* filesystem version */
    wr32(boot + 44, 2);               /* root cluster */
    wr16(boot + 48, 1);               /* FSInfo sector */
    wr16(boot + 50, 6);               /* backup boot sector */
    boot[64] = 0x80;                  /* drive number */
    boot[66] = 0x29;                  /* extended boot signature */
    wr32(boot + 67, volume_id);
    copy_buf(boot + 71, label11, 11);
    copy_buf(boot + 82, (const uint8_t *)"FAT32   ", 8);
    boot[90] = 0xFA; boot[91] = 0xF4; /* cli; hlt — not bootable code */
    boot[92] = 0xEB; boot[93] = 0xFD; /* jmp back to hlt */
    boot[510] = 0x55;
    boot[511] = 0xAA;

    /* Invalidate any previous filesystem first, write the real boot
     * sector last: an interrupted format never mounts. */
    rc = zero_sectors(dev, start_lba, 0, 32);       /* reserved area */
    if (rc != 0)
        return rc;
    rc = zero_sectors(dev, start_lba, 32, 2u * (uint64_t)fat_size);
    if (rc != 0)
        return rc;
    rc = zero_sectors(dev, start_lba, data_start, spc); /* root cluster */
    if (rc != 0)
        return rc;

    /* FAT[0] = media descriptor, FAT[1] = EOC/clean, FAT[2] = root EOC. */
    zero_buf(sector, sizeof(sector));
    wr32(sector + 0, 0x0FFFFFF8u);
    wr32(sector + 4, 0x0FFFFFFFu);
    wr32(sector + 8, FAT_EOC);
    if (dev->write(dev->ctx, start_lba + 32, 1, sector) != 0 ||
        dev->write(dev->ctx, start_lba + 32 + fat_size, 1, sector) != 0)
        return FAT32_ERR_IO;

    /* FSInfo (sector 1, copy at 7 behind the backup boot sector). */
    zero_buf(sector, sizeof(sector));
    wr32(sector + 0, FSINFO_LEAD_SIG);
    wr32(sector + 484, FSINFO_STRUC_SIG);
    wr32(sector + 488, clusters - 1); /* root cluster is allocated */
    wr32(sector + 492, 3);            /* next free cluster hint */
    wr32(sector + 508, FSINFO_TRAIL_SIG);
    if (dev->write(dev->ctx, start_lba + 1, 1, sector) != 0 ||
        dev->write(dev->ctx, start_lba + 7, 1, sector) != 0)
        return FAT32_ERR_IO;

    /* Volume label entry in the root directory. */
    zero_buf(sector, sizeof(sector));
    fill_entry(sector, label11, ATTR_VOLUME_ID, 0, 0);
    if (dev->write(dev->ctx, start_lba + data_start, 1, sector) != 0)
        return FAT32_ERR_IO;

    /* Backup boot sector, then the real one. */
    if (dev->write(dev->ctx, start_lba + 6, 1, boot) != 0)
        return FAT32_ERR_IO;
    if (dev->write(dev->ctx, start_lba + 0, 1, boot) != 0)
        return FAT32_ERR_IO;
    if (dev->flush != NULL && dev->flush(dev->ctx) != 0)
        return FAT32_ERR_IO;
    return 0;
}
