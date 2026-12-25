/* VirtIO network device driver, LEGACY (transitional) PCI transport
 * only, mirroring the design of drivers/virtio_blk.c (this header
 * deliberately does not include it: the two drivers share a style,
 * not code, so either can change without breaking the other).
 *
 * Target: QEMU `-netdev user,id=net0 -device
 * virtio-net-pci,netdev=net0,disable-modern=on` (vendor 0x1AF4,
 * device 0x1000, BAR0 = legacy I/O port region). The modern
 * transport (device 0x1041, MMIO capabilities) is rejected with
 * VIRTIO_NET_ERR_UNSUPP.
 *
 * Design choices (M9, deliberately small):
 *  - Two virtqueues: RX (0) and TX (1). No control queue: only
 *    VIRTIO_NET_F_MAC and VIRTIO_NET_F_STATUS are accepted, so there
 *    is no checksum offload, no GSO/TSO and no mergeable RX buffers.
 *    The per-packet virtio_net_hdr is therefore the 10-byte legacy
 *    form (no num_buffers field) and is always zeroed on TX and
 *    required to carry no GSO on RX.
 *  - Completion by POLLING the used rings; the avail rings ask the
 *    device not to interrupt. Calls must be serialised by the
 *    caller and must not be made from interrupt context.
 *  - RX: up to VIRTIO_NET_RX_BUFS pre-posted 2 KiB bounce buffers
 *    (fewer if the device queue is smaller). virtio_net_rx_poll()
 *    copies one frame into the caller's buffer and immediately
 *    re-posts the descriptor. Invalid/oversize frames are dropped
 *    inside the driver and counted in rx_dropped; polling continues
 *    with the next queued frame.
 *  - TX: one bounce buffer, one descriptor, synchronous: the call
 *    polls (bounded) for completion before returning. A TX timeout
 *    poisons the device (broken=1, later calls fail with
 *    VIRTIO_NET_ERR_IO) because a late completion could otherwise
 *    corrupt the reused descriptor; re-initialise to recover.
 *  - Queue sizes are read-only on the legacy transport (QEMU offers
 *    256), so rings are allocated at full device size and queues
 *    above VIRTIO_NET_MAX_QUEUE are rejected rather than truncated.
 *  - MAC comes from the device config space when F_MAC is offered;
 *    otherwise a fixed locally-administered address is used. */
#ifndef TUSHI_DRIVERS_VIRTIO_NET_H
#define TUSHI_DRIVERS_VIRTIO_NET_H

#include <stdint.h>
#include "pci.h"

#define VIRTIO_NET_VENDOR_ID       0x1AF4u
#define VIRTIO_NET_DEVICE_ID       0x1000u /* transitional/legacy */
#define VIRTIO_NET_DEVICE_ID_MODERN 0x1041u /* not supported */

#define VIRTIO_NET_MAX_QUEUE  1024u
#define VIRTIO_NET_RX_BUFS    32u   /* pre-posted RX descriptors */
#define VIRTIO_NET_BUF_SIZE   2048u /* per RX/TX bounce buffer */
#define VIRTIO_NET_MAX_FRAME  1514u /* Ethernet header + 1500 MTU */
#define VIRTIO_NET_HDR_SIZE   10u   /* legacy, no MRG_RXBUF */

#define VIRTIO_NET_OK          0
#define VIRTIO_NET_ERR_INVAL   (-1) /* bad argument / not initialised */
#define VIRTIO_NET_ERR_IO      (-2) /* device error / poisoned */
#define VIRTIO_NET_ERR_UNSUPP  (-3) /* modern device, non-I/O BAR, big queue */
#define VIRTIO_NET_ERR_TIMEOUT (-4) /* bounded poll expired */
#define VIRTIO_NET_ERR_NOMEM   (-5) /* DMA allocation failed */
#define VIRTIO_NET_ERR_NODEV   (-6) /* not a virtio-net device */

/* Per-packet header (device-visible layout, 10 bytes legacy form). */
typedef struct {
    uint8_t flags;
    uint8_t gso_type;
    uint16_t hdr_len;
    uint16_t gso_size;
    uint16_t csum_start;
    uint16_t csum_offset;
} virtio_net_hdr_t;

_Static_assert(sizeof(virtio_net_hdr_t) == VIRTIO_NET_HDR_SIZE,
               "legacy virtio_net_hdr must be 10 bytes");

/* Split virtqueue pieces (device-visible layouts). flags/idx are
 * volatile: idx is written by one side and polled by the other. */
typedef struct {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} vnet_desc_t;

typedef struct {
    volatile uint16_t flags;
    volatile uint16_t idx;
    /* uint16_t ring[queue_size] follows */
} vnet_avail_t;

typedef struct {
    volatile uint16_t flags;
    volatile uint16_t idx;
    /* vnet_used_elem_t ring[queue_size] follows */
} vnet_used_t;

typedef struct {
    uint32_t id;
    uint32_t len;
} vnet_used_elem_t;

/* Pages (4 KiB) for a legacy split virtqueue of `qsize` entries:
 * descriptor table + avail ring, then the used ring page-aligned.
 * Pure function; 0 for qsize == 0. Header-inline so host tests can
 * check the arithmetic without linking the driver. */
static inline uint32_t virtio_net_queue_pages(uint16_t qsize)
{
    if (qsize == 0)
        return 0;
    uint32_t desc_avail = 16u * (uint32_t)qsize        /* descriptors */
                        + 4u + 2u * (uint32_t)qsize;   /* avail ring */
    uint32_t used_off = (desc_avail + 4095u) & ~4095u;
    uint32_t total = used_off + 4u + 8u * (uint32_t)qsize; /* used ring */
    return (total + 4095u) / 4096u;
}

typedef struct {
    uint16_t size;
    uint16_t avail_idx;    /* next avail slot we will publish */
    uint16_t last_used_idx;
    uint64_t pa;
    vnet_desc_t *desc;
    vnet_avail_t *avail;
    vnet_used_t *used;
} vnet_queue_t;

typedef struct virtio_net {
    uint16_t io_base;  /* BAR0 I/O port base; 0 = not initialised */
    int present;       /* init succeeded, device usable */
    int broken;        /* poisoned after TX timeout/protocol error */
    int has_status;    /* VIRTIO_NET_F_STATUS negotiated */
    uint8_t mac[6];

    vnet_queue_t rxq;
    vnet_queue_t txq;
    uint32_t rx_bufs;      /* descriptors actually pre-posted */
    uint64_t rx_buf_pa;
    uint8_t *rx_buf;       /* rx_bufs * VIRTIO_NET_BUF_SIZE */
    uint64_t tx_buf_pa;
    uint8_t *tx_buf;       /* VIRTIO_NET_BUF_SIZE */

    uint64_t rx_packets;   /* frames handed to the caller */
    uint64_t tx_packets;   /* frames completed by the device */
    uint64_t rx_dropped;   /* invalid/oversize frames discarded */
} virtio_net_t;

/* Initialise `vn` (zeroed/fresh; not re-entrant) for PCI device
 * `pci`, enabling I/O space + bus mastering. Callback contract is
 * the same as virtio_blk_init: alloc_contig_frames returns the
 * physical address of n contiguous zeroed 4 KiB frames or 0;
 * phys_to_virt maps it to a writable kernel VA or NULL. No free
 * callback: frames of a failed init leak (bounded) and frames of a
 * live device are held for its lifetime.
 * Returns VIRTIO_NET_OK or a negative VIRTIO_NET_ERR_*. */
int virtio_net_init(virtio_net_t *vn, const pci_device_t *pci,
                    uint64_t (*alloc_contig_frames)(uint32_t n, void *ctx),
                    void *(*phys_to_virt)(uint64_t pa, void *ctx),
                    void *ctx);

/* Transmit one Ethernet frame (14..VIRTIO_NET_MAX_FRAME bytes, no
 * FCS). Synchronous and bounded. Returns VIRTIO_NET_OK or negative. */
int virtio_net_tx(virtio_net_t *vn, const uint8_t *frame, uint32_t len);

/* Poll for one received frame: copies it (without the virtio
 * header) into buf[cap] and returns its length (> 0), returns 0 if
 * no frame is queued, or a negative VIRTIO_NET_ERR_*. Frames larger
 * than `cap` are dropped and counted, not truncated. */
int virtio_net_rx_poll(virtio_net_t *vn, uint8_t *buf, uint32_t cap);

/* 1 after a successful init (and until poisoned), else 0. */
int virtio_net_present(const virtio_net_t *vn);

/* Copy the station MAC into out[6] (zeroed if vn is NULL). */
void virtio_net_mac(const virtio_net_t *vn, uint8_t out[6]);

/* Link state: config-space status bit when F_STATUS was negotiated,
 * otherwise assumed up while present. 0 when not present/broken. */
int virtio_net_link_up(virtio_net_t *vn);

#endif /* TUSHI_DRIVERS_VIRTIO_NET_H */
