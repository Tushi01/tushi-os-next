/* Blockdev shim over the M10 raw-disk syscalls, shared by the
 * installer and updater (ring 3, root only in the kernel).
 * A window [off, off+count) of one disk is exposed as a blockdev
 * so fs/fat32.c and fs/tushifs.c run unchanged in user space. */
#ifndef TUSHI_APPS_DISK_SHIM_H
#define TUSHI_APPS_DISK_SHIM_H

#include "tushi.h"
#include "block.h"

typedef struct {
    uint64_t index;
    uint64_t off;
    uint64_t count;
} disk_shim_ctx_t;

static int shim_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    disk_shim_ctx_t *s = ctx;
    if (lba > s->count || (uint64_t)count > s->count - lba)
        return BLOCK_ERR_RANGE;
    uint8_t *p = buf;
    while (count > 0) {
        uint32_t chunk = count > TUSHI_DISK_MAX_SECTORS
                             ? TUSHI_DISK_MAX_SECTORS
                             : count;
        if (disk_read(s->index, s->off + lba, p, chunk) != 0)
            return BLOCK_ERR_IO;
        p += (uint64_t)chunk * 512;
        lba += chunk;
        count -= chunk;
    }
    return BLOCK_OK;
}
static int shim_write(void *ctx, uint64_t lba, uint32_t count,
                      const void *buf)
{
    disk_shim_ctx_t *s = ctx;
    if (lba > s->count || (uint64_t)count > s->count - lba)
        return BLOCK_ERR_RANGE;
    const uint8_t *p = buf;
    while (count > 0) {
        uint32_t chunk = count > TUSHI_DISK_MAX_SECTORS
                             ? TUSHI_DISK_MAX_SECTORS
                             : count;
        if (disk_write(s->index, s->off + lba, p, chunk) != 0)
            return BLOCK_ERR_IO;
        p += (uint64_t)chunk * 512;
        lba += chunk;
        count -= chunk;
    }
    return BLOCK_OK;
}
static int shim_flush(void *ctx)
{
    (void)ctx; /* DISK_WRITE flushes in the kernel */
    return BLOCK_OK;
}
static void shim_init(blockdev_t *dev, disk_shim_ctx_t *ctx,
                      uint64_t index, uint64_t off, uint64_t count)
{
    ctx->index = index;
    ctx->off = off;
    ctx->count = count;
    dev->ctx = ctx;
    dev->sector_count = count;
    dev->read = shim_read;
    dev->write = shim_write;
    dev->flush = shim_flush;
}

/* Read a whole file from the live filesystem. NULL on error. */
static uint8_t *read_whole_file(const char *path, uint64_t *len_out)
{
    tushi_stat_t st;
    if (stat(path, &st) != 0 || st.is_dir || st.size > 8 * 1024 * 1024)
        return NULL;
    uint8_t *buf = malloc(st.size ? (size_t)st.size : 1);
    if (!buf)
        return NULL;
    int64_t fd = open(path, TUSHI_OPEN_READ_ONLY);
    if (fd < 0) {
        free(buf);
        return NULL;
    }
    uint64_t done = 0;
    while (done < st.size) {
        /* Syscall transfer cap is 64 KiB; chunk below it. */
        uint64_t want = st.size - done;
        if (want > 32768)
            want = 32768;
        int64_t got = read(fd, buf + done, want);
        if (got <= 0) {
            close(fd);
            free(buf);
            return NULL;
        }
        done += (uint64_t)got;
    }
    close(fd);
    *len_out = done;
    return buf;
}

#endif
