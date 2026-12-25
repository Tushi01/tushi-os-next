/* VirtIO block, legacy PCI transport. See virtio_blk.h for the design
 * choices and limits (polling, bounce buffer, legacy only). */
#include "virtio_blk.h"
#include "hal.h"

/* Legacy I/O register offsets from BAR0. */
#define VIRTIO_PCI_HOST_FEATURES  0x00u /* u32 */
#define VIRTIO_PCI_GUEST_FEATURES 0x04u /* u32 */
#define VIRTIO_PCI_QUEUE_PFN      0x08u /* u32 */
#define VIRTIO_PCI_QUEUE_NUM     0x0Cu /* u16 */
#define VIRTIO_PCI_QUEUE_SEL     0x0Eu /* u16 */
#define VIRTIO_PCI_QUEUE_NOTIFY   0x10u /* u16 */
#define VIRTIO_PCI_STATUS         0x12u /* u8 */
#define VIRTIO_PCI_ISR            0x13u /* u8, read to acknowledge */
#define VIRTIO_BLK_CONFIG         0x14u /* capacity u64 at +0 */

#define VIRTIO_STATUS_ACKNOWLEDGE 1u
#define VIRTIO_STATUS_DRIVER      2u
#define VIRTIO_STATUS_DRIVER_OK   4u
#define VIRTIO_STATUS_FAILED      128u

#define VIRTIO_BLK_F_RO    (1u << 5)
#define VIRTIO_BLK_F_FLUSH (1u << 9)

#define VIRTIO_BLK_T_IN    0u
#define VIRTIO_BLK_T_OUT   1u
#define VIRTIO_BLK_T_FLUSH 4u

#define VRING_DESC_F_NEXT  1u
#define VRING_DESC_F_WRITE 2u
#define VRING_AVAIL_F_NO_INTERRUPT 1u

#define PAGE_SIZE 4096u
/* Bounded polling: at roughly a pause+port-read per iteration this is
 * on the order of seconds on real hardware, far beyond QEMU latency.
 * The bound exists so a wedged device errors instead of hanging. */
#define VIRTIO_POLL_LIMIT 10000000u

/* Full memory barrier: orders descriptor/ring writes before the avail
 * index update and notify, and used-ring reads before data reads.
 * hal.h has no fence helper; mfence is the conservative choice. */
static void io_barrier(void)
{
    __asm__ volatile("mfence" ::: "memory");
}

uint32_t virtio_queue_pages(uint16_t qsize)
{
    if (qsize == 0)
        return 0;
    uint32_t desc_avail = 16u * (uint32_t)qsize        /* descriptors */
                        + 4u + 2u * (uint32_t)qsize;   /* avail ring */
    uint32_t used_off = (desc_avail + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u);
    uint32_t total = used_off + 4u + 8u * (uint32_t)qsize; /* used ring */
    return (total + PAGE_SIZE - 1u) / PAGE_SIZE;
}

/* Volatile byte loops: no implicit memcpy/memset in freestanding
 * builds (same convention as mm/), and the bounce buffer is DMA
 * memory the compiler must not cache or optimise away. */
static void copy_to_bounce(virtio_blk_t *vb, const uint8_t *src, uint32_t n)
{
    volatile uint8_t *dst = vb->bounce;
    for (uint32_t i = 0; i < n; i++)
        dst[i] = src[i];
}

static void copy_from_bounce(virtio_blk_t *vb, uint8_t *dst, uint32_t n)
{
    const volatile uint8_t *src = vb->bounce;
    for (uint32_t i = 0; i < n; i++)
        dst[i] = src[i];
}

static void zero_mem(void *ptr, uint32_t n)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    for (uint32_t i = 0; i < n; i++)
        p[i] = 0;
}

/* Submit one request and poll for completion. Data (if data_len > 0)
 * is already in / lands in the bounce buffer. Descriptors 0..2 are
 * reused every time: exactly one request is ever in flight. */
static int virtio_blk_submit(virtio_blk_t *vb, uint32_t type,
                             uint64_t sector, uint32_t data_len)
{
    if (vb->broken)
        return BLOCK_ERR_IO;

    volatile virtio_blk_req_hdr_t *hdr = vb->hdr;
    hdr->type = type;
    hdr->reserved = 0;
    hdr->sector = sector;
    *vb->status = 0xFFu; /* sentinel: device overwrites with 0/1/2 */

    virtio_desc_t *desc = vb->desc;
    desc[0].addr = vb->ctrl_pa;
    desc[0].len = (uint32_t)sizeof(virtio_blk_req_hdr_t);
    desc[0].flags = VRING_DESC_F_NEXT;
    desc[0].next = 1;

    uint16_t status_desc;
    if (data_len > 0) {
        desc[1].addr = vb->bounce_pa;
        desc[1].len = data_len;
        desc[1].flags = (uint16_t)(VRING_DESC_F_NEXT
            | (type == VIRTIO_BLK_T_IN ? VRING_DESC_F_WRITE : 0u));
        desc[1].next = 2;
        status_desc = 2;
    } else {
        status_desc = 1; /* flush: header + status only */
    }
    desc[status_desc].addr = vb->ctrl_pa + sizeof(virtio_blk_req_hdr_t);
    desc[status_desc].len = 1;
    desc[status_desc].flags = VRING_DESC_F_WRITE;
    desc[status_desc].next = 0;

    io_barrier();
    volatile uint16_t *avail_ring = (volatile uint16_t *)(vb->avail + 1);
    avail_ring[vb->avail_idx % vb->queue_size] = 0; /* head descriptor */
    io_barrier();
    vb->avail->idx = (uint16_t)(vb->avail_idx + 1u);
    vb->avail_idx = (uint16_t)(vb->avail_idx + 1u);
    io_barrier();
    hal_outw((uint16_t)(vb->io_base + VIRTIO_PCI_QUEUE_NOTIFY), 0);

    uint32_t spins = 0;
    while (vb->used->idx == vb->last_used_idx) {
        if (++spins > VIRTIO_POLL_LIMIT) {
            vb->broken = 1; /* late completion would corrupt reuse */
            return BLOCK_ERR_TIMEOUT;
        }
        hal_pause();
    }
    io_barrier();

    const volatile virtio_used_elem_t *used_ring =
        (const volatile virtio_used_elem_t *)(vb->used + 1);
    uint32_t elem_id = used_ring[vb->last_used_idx % vb->queue_size].id;
    uint32_t elem_len = used_ring[vb->last_used_idx % vb->queue_size].len;
    vb->last_used_idx = (uint16_t)(vb->last_used_idx + 1u);
    (void)hal_inb((uint16_t)(vb->io_base + VIRTIO_PCI_ISR)); /* ack */

    if (elem_id != 0) {
        vb->broken = 1;
        return BLOCK_ERR_IO;
    }
    uint8_t status = *vb->status;
    if (status == 1u)
        return BLOCK_ERR_IO;
    if (status == 2u)
        return BLOCK_ERR_UNSUPP;
    if (status != 0u)
        return BLOCK_ERR_IO;
    if (type == VIRTIO_BLK_T_IN && elem_len < data_len + 1u)
        return BLOCK_ERR_IO; /* short read: data + status not written */
    if (elem_len > data_len + 1u) {
        vb->broken = 1;
        return BLOCK_ERR_IO; /* device wrote past the data buffer */
    }
    return BLOCK_OK;
}

static int virtio_blk_rw(void *ctx, uint64_t lba, uint32_t count,
                         void *buf, int is_write)
{
    virtio_blk_t *vb = (virtio_blk_t *)ctx;
    if (vb == 0 || vb->io_base == 0)
        return BLOCK_ERR_INVAL;
    if (count == 0)
        return BLOCK_OK;
    if (buf == 0)
        return BLOCK_ERR_INVAL;
    if (is_write && vb->read_only)
        return BLOCK_ERR_READONLY;
    if (lba > vb->capacity || (uint64_t)count > vb->capacity - lba)
        return BLOCK_ERR_RANGE;

    uint8_t *p = (uint8_t *)buf;
    while (count > 0) {
        uint32_t chunk = count > VIRTIO_BLK_CHUNK_SECTORS
                       ? VIRTIO_BLK_CHUNK_SECTORS : count;
        uint32_t bytes = chunk * BLOCK_SECTOR_SIZE;
        if (is_write)
            copy_to_bounce(vb, p, bytes);
        int rc = virtio_blk_submit(vb,
                                   is_write ? VIRTIO_BLK_T_OUT
                                            : VIRTIO_BLK_T_IN,
                                   lba, bytes);
        if (rc != BLOCK_OK)
            return rc; /* earlier chunks already transferred */
        if (!is_write)
            copy_from_bounce(vb, p, bytes);
        p += bytes;
        lba += chunk;
        count -= chunk;
    }
    return BLOCK_OK;
}

static int virtio_blk_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    return virtio_blk_rw(ctx, lba, count, buf, 0);
}

static int virtio_blk_write(void *ctx, uint64_t lba, uint32_t count,
                            const void *buf)
{
    return virtio_blk_rw(ctx, lba, count, (void *)buf, 1);
}

static int virtio_blk_flush(void *ctx)
{
    virtio_blk_t *vb = (virtio_blk_t *)ctx;
    if (vb == 0 || vb->io_base == 0)
        return BLOCK_ERR_INVAL;
    if (!vb->has_flush)
        return BLOCK_OK; /* not offered: documented no-op */
    return virtio_blk_submit(vb, VIRTIO_BLK_T_FLUSH, 0, 0);
}


static void virtio_blk_fail(uint16_t io_base)
{
    uint8_t status = hal_inb((uint16_t)(io_base + VIRTIO_PCI_STATUS));
    hal_outb((uint16_t)(io_base + VIRTIO_PCI_STATUS),
             (uint8_t)(status | VIRTIO_STATUS_FAILED));
}

int virtio_blk_init(virtio_blk_t *vb, const pci_device_t *pci,
                    uint64_t (*alloc_contig_frames)(uint32_t n, void *ctx),
                    void *(*phys_to_virt)(uint64_t pa, void *ctx),
                    void *ctx)
{
    if (vb == 0 || pci == 0 || alloc_contig_frames == 0
        || phys_to_virt == 0)
        return BLOCK_ERR_INVAL;
    if (pci->vendor != VIRTIO_PCI_VENDOR_ID)
        return BLOCK_ERR_NODEV;
    if (pci->device == VIRTIO_BLK_DEVICE_ID_MODERN)
        return BLOCK_ERR_UNSUPP; /* modern transport not implemented */
    if (pci->device != VIRTIO_BLK_DEVICE_ID)
        return BLOCK_ERR_NODEV;

    pci_bar_t bar0;
    if (pci_bar_decode(pci->bar[0], pci->bar[1], &bar0) != 0
        || !bar0.is_io || bar0.addr == 0 || bar0.addr > 0xFFFFu - 0x20u)
        return BLOCK_ERR_UNSUPP; /* legacy needs the I/O BAR */
    uint16_t io_base = (uint16_t)bar0.addr;

    zero_mem(vb, (uint32_t)sizeof(*vb));
    vb->io_base = io_base;

    pci_enable_bus_master(pci);

    /* Legacy initialisation sequence. */
    hal_outb((uint16_t)(io_base + VIRTIO_PCI_STATUS), 0); /* reset */
    uint32_t spins = 0;
    while (hal_inb((uint16_t)(io_base + VIRTIO_PCI_STATUS)) != 0) {
        if (++spins > VIRTIO_POLL_LIMIT)
            return BLOCK_ERR_TIMEOUT;
        hal_pause();
    }
    hal_outb((uint16_t)(io_base + VIRTIO_PCI_STATUS),
             (uint8_t)VIRTIO_STATUS_ACKNOWLEDGE);
    hal_outb((uint16_t)(io_base + VIRTIO_PCI_STATUS),
             (uint8_t)(VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER));

    uint32_t host_features =
        hal_inl((uint16_t)(io_base + VIRTIO_PCI_HOST_FEATURES));
    vb->read_only = (host_features & VIRTIO_BLK_F_RO) != 0;
    vb->has_flush = (host_features & VIRTIO_BLK_F_FLUSH) != 0;
    uint32_t guest_features = host_features
                            & (VIRTIO_BLK_F_RO | VIRTIO_BLK_F_FLUSH);
    hal_outl((uint16_t)(io_base + VIRTIO_PCI_GUEST_FEATURES),
             guest_features);

    hal_outw((uint16_t)(io_base + VIRTIO_PCI_QUEUE_SEL), 0);
    uint16_t qsize = hal_inw((uint16_t)(io_base + VIRTIO_PCI_QUEUE_NUM));
    if (qsize == 0) {
        virtio_blk_fail(io_base);
        return BLOCK_ERR_NODEV;
    }
    if (qsize < 3 || qsize > VIRTIO_BLK_MAX_QUEUE) {
        /* < 3 cannot hold a header+data+status chain; > max cannot be
         * negotiated down on the legacy transport. */
        virtio_blk_fail(io_base);
        return BLOCK_ERR_UNSUPP;
    }
    vb->queue_size = qsize;

    uint32_t queue_pages = virtio_queue_pages(qsize);
    /* One allocation: queue pages, then a control page (header+status),
     * then the bounce page. Single alloc = no partial-failure leak. */
    uint32_t total_pages = queue_pages + 2u;
    uint64_t pa = alloc_contig_frames(total_pages, ctx);
    if (pa == 0 || (pa & (PAGE_SIZE - 1u)) != 0
        || (pa >> 12) > 0xFFFFFFFFull) {
        virtio_blk_fail(io_base);
        return BLOCK_ERR_NOMEM;
    }
    uint8_t *virt = (uint8_t *)phys_to_virt(pa, ctx);
    if (virt == 0) {
        virtio_blk_fail(io_base);
        return BLOCK_ERR_NOMEM; /* frames leak: no free callback */
    }
    zero_mem(virt, total_pages * PAGE_SIZE);

    vb->queue_pa = pa;
    vb->desc = (virtio_desc_t *)virt;
    vb->avail = (virtio_avail_t *)(virt + 16u * (uint32_t)qsize);
    uint32_t desc_avail = 16u * (uint32_t)qsize + 4u + 2u * (uint32_t)qsize;
    uint32_t used_off = (desc_avail + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u);
    vb->used = (virtio_used_t *)(virt + used_off);
    vb->avail->flags = VRING_AVAIL_F_NO_INTERRUPT; /* polling driver */

    vb->ctrl_pa = pa + (uint64_t)queue_pages * PAGE_SIZE;
    vb->hdr = (virtio_blk_req_hdr_t *)(virt + queue_pages * PAGE_SIZE);
    vb->status = (volatile uint8_t *)vb->hdr
               + sizeof(virtio_blk_req_hdr_t);
    vb->bounce_pa = vb->ctrl_pa + PAGE_SIZE;
    vb->bounce = virt + (queue_pages + 1u) * PAGE_SIZE;

    io_barrier();
    hal_outl((uint16_t)(io_base + VIRTIO_PCI_QUEUE_PFN),
             (uint32_t)(pa >> 12));

    uint32_t cap_lo = hal_inl((uint16_t)(io_base + VIRTIO_BLK_CONFIG));
    uint32_t cap_hi = hal_inl((uint16_t)(io_base + VIRTIO_BLK_CONFIG + 4u));
    vb->capacity = (uint64_t)cap_lo | ((uint64_t)cap_hi << 32);
    if (vb->capacity == 0) {
        virtio_blk_fail(io_base);
        return BLOCK_ERR_NODEV;
    }

    hal_outb((uint16_t)(io_base + VIRTIO_PCI_STATUS),
             (uint8_t)(VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER
                       | VIRTIO_STATUS_DRIVER_OK));

    vb->dev.ctx = vb;
    vb->dev.sector_count = vb->capacity;
    vb->dev.read = virtio_blk_read;
    vb->dev.write = virtio_blk_write;
    vb->dev.flush = virtio_blk_flush;
    return BLOCK_OK;
}
