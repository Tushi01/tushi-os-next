/* Block device interface shared by storage drivers and filesystems.
 *
 * A blockdev is a flat array of 512-byte sectors. read/write transfer
 * `count` consecutive sectors starting at `lba` to/from a kernel virtual
 * buffer of any alignment; the driver is responsible for DMA addressing
 * (e.g. via its own bounce buffer), so callers never pass physical
 * addresses and never need physically contiguous buffers.
 *
 * Return 0 on success, a negative BLOCK_ERR_* on failure. On failure a
 * multi-sector transfer may have partially completed; there is no
 * atomicity guarantee. count == 0 is a successful no-op.
 *
 * flush() asks the device to make prior writes durable. It may be NULL,
 * meaning the driver offers no flush (callers then get no durability
 * guarantee from flushing). A non-NULL flush that returns 0 means the
 * device acknowledged durability, unless the driver documents otherwise.
 *
 * Concurrency: unless a driver documents otherwise, calls on one
 * blockdev must be serialised by the caller. */
#ifndef TUSHI_DRIVERS_BLOCK_H
#define TUSHI_DRIVERS_BLOCK_H

#include <stdint.h>

#define BLOCK_SECTOR_SIZE 512u

#define BLOCK_OK            0
#define BLOCK_ERR_INVAL    (-1) /* bad argument / not initialised */
#define BLOCK_ERR_IO       (-2) /* device reported an I/O error */
#define BLOCK_ERR_UNSUPP   (-3) /* operation/device not supported */
#define BLOCK_ERR_RANGE    (-4) /* lba/count outside the device */
#define BLOCK_ERR_READONLY (-5) /* write attempted on read-only device */
#define BLOCK_ERR_TIMEOUT  (-6) /* device did not complete in time */
#define BLOCK_ERR_NOMEM    (-7) /* DMA memory allocation failed */
#define BLOCK_ERR_NODEV    (-8) /* no such device */

typedef struct blockdev {
    void *ctx;
    uint64_t sector_count; /* 512-byte sectors */
    int (*read)(void *ctx, uint64_t lba, uint32_t count, void *buf);
    int (*write)(void *ctx, uint64_t lba, uint32_t count, const void *buf);
    int (*flush)(void *ctx); /* may be NULL */
} blockdev_t;

#endif /* TUSHI_DRIVERS_BLOCK_H */
