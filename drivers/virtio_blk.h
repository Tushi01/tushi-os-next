/* VirtIO block device driver, LEGACY (transitional) PCI transport only.
 *
 * Target: QEMU q35 `-device virtio-blk-pci` (vendor 0x1AF4, device
 * 0x1001, BAR0 = legacy I/O port region). The modern transport
 * (device 0x1042, MMIO capabilities) is NOT supported and is rejected
 * with BLOCK_ERR_UNSUPP; use a transitional device.
 *
 * Design choices (v1, deliberately small):
 *  - One virtqueue, one request in flight, completion by POLLING the
 *    used ring (bounded). No IRQ handling; the avail ring asks the
 *    device not to interrupt. Calls must be serialised by the caller
 *    and must not be made from interrupt context.
 *  - Data always goes through a private 4 KiB DMA bounce buffer, so
 *    transfers are split into chunks of at most 8 sectors and caller
 *    buffers need no physical contiguity or alignment. This caps
 *    throughput (extra copy, one small request at a time) in exchange
 *    for correctness with any kernel virtual address; no virt_to_phys
 *    callback is needed.
 *  - Features: only VIRTIO_BLK_F_FLUSH and VIRTIO_BLK_F_RO are
 *    accepted. A read-only device mounts read-only: reads work,
 *    writes fail with BLOCK_ERR_READONLY. If flush was not offered,
 *    dev.flush is still provided but is a no-op returning 0 (no
 *    durability guarantee in that case).
 *  - Queue size: legacy QUEUE_NUM is read-only (the guest cannot
 *    negotiate it down; QEMU offers 256), so queues up to
 *    VIRTIO_BLK_MAX_QUEUE are allocated at full size and larger
 *    ones rejected with BLOCK_ERR_UNSUPP rather than truncating.
 *  - A completion timeout poisons the device: later calls fail with
 *    BLOCK_ERR_IO, because a late completion could otherwise corrupt
 *    the next request reusing the same descriptors. Re-initialise
 *    (device reset) to recover. */
#ifndef TUSHI_DRIVERS_VIRTIO_BLK_H
#define TUSHI_DRIVERS_VIRTIO_BLK_H

#include <stdint.h>
#include "block.h"
#include "pci.h"

#define VIRTIO_PCI_VENDOR_ID   0x1AF4u
#define VIRTIO_BLK_DEVICE_ID   0x1001u /* transitional/legacy */
#define VIRTIO_BLK_DEVICE_ID_MODERN 0x1042u /* not supported */

#define VIRTIO_BLK_MAX_QUEUE   1024u
#define VIRTIO_BLK_CHUNK_SECTORS 8u /* bounce buffer 4 KiB / 512 */

/* VirtIO block request header (device-visible layout, 16 bytes). */
typedef struct {
    uint32_t type;     /* 0 = read, 1 = write, 4 = flush */
    uint32_t reserved;
    uint64_t sector;
} virtio_blk_req_hdr_t;

/* Split virtqueue descriptor (device-visible layout, 16 bytes). */
typedef struct {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} virtio_desc_t;

/* Avail/used ring heads; the ring entries follow immediately after.
 * flags/idx are volatile: idx is written by one side and polled by
 * the other. */
typedef struct {
    volatile uint16_t flags;
    volatile uint16_t idx;
    /* uint16_t ring[queue_size] follows */
} virtio_avail_t;

typedef struct {
    volatile uint16_t flags;
    volatile uint16_t idx;
    /* virtio_used_elem_t ring[queue_size] follows */
} virtio_used_t;

typedef struct {
    uint32_t id;
    uint32_t len;
} virtio_used_elem_t;

/* Pages (4 KiB) needed for a legacy split virtqueue of `qsize`
 * entries: descriptor table + avail ring, then the used ring aligned
 * to a fresh page. Pure function; returns 0 for qsize == 0. */
uint32_t virtio_queue_pages(uint16_t qsize);

typedef struct virtio_blk {
    blockdev_t dev; /* dev.ctx points back to this struct */

    uint16_t io_base;      /* BAR0 I/O port base; 0 = not initialised */
    uint16_t queue_size;
    uint16_t avail_idx;    /* next avail index we will publish */
    uint16_t last_used_idx;
    uint64_t capacity;     /* sectors (== dev.sector_count) */
    int has_flush;         /* VIRTIO_BLK_F_FLUSH negotiated */
    int read_only;         /* VIRTIO_BLK_F_RO offered by the device */
    int broken;            /* set after timeout/protocol error */

    uint64_t queue_pa;
    virtio_desc_t *desc;
    virtio_avail_t *avail;
    virtio_used_t *used;

    uint64_t ctrl_pa;      /* page holding request header + status */
    virtio_blk_req_hdr_t *hdr;
    volatile uint8_t *status;

    uint64_t bounce_pa;    /* 4 KiB DMA bounce buffer */
    uint8_t *bounce;
} virtio_blk_t;

/* Initialise `vb` (must be zeroed/fresh; not re-entrant) for the PCI
 * device `pci`, enabling I/O space + bus mastering on it.
 *
 * `alloc_contig_frames(n, ctx)` must return the physical address of n
 * contiguous, zeroed 4 KiB frames, or 0 on failure. There is no free
 * callback: frames allocated by a failed init leak (bounded, a few
 * pages) and frames of a live device are held for its lifetime.
 * `phys_to_virt(pa, ctx)` must map a physical address returned by the
 * allocator to a writable kernel virtual address (e.g. the direct
 * map), or return NULL.
 *
 * On success vb->dev is a ready blockdev. Returns 0 or a negative
 * BLOCK_ERR_*: NODEV (not a virtio device / zero capacity), UNSUPP
 * (modern device, non-I/O BAR0, oversized queue), NOMEM, INVAL. */
int virtio_blk_init(virtio_blk_t *vb, const pci_device_t *pci,
                    uint64_t (*alloc_contig_frames)(uint32_t n, void *ctx),
                    void *(*phys_to_virt)(uint64_t pa, void *ctx),
                    void *ctx);

#endif /* TUSHI_DRIVERS_VIRTIO_BLK_H */
