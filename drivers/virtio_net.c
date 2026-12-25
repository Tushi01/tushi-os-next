/* VirtIO net, legacy PCI transport. See virtio_net.h for the design
 * choices and limits (polling, bounce buffers, legacy only). */
#include "virtio_net.h"
#include "hal.h"

/* Legacy I/O register offsets from BAR0. */
#define VIRTIO_PCI_HOST_FEATURES  0x00u /* u32 */
#define VIRTIO_PCI_GUEST_FEATURES 0x04u /* u32 */
#define VIRTIO_PCI_QUEUE_PFN      0x08u /* u32 */
#define VIRTIO_PCI_QUEUE_NUM      0x0Cu /* u16 */
#define VIRTIO_PCI_QUEUE_SEL     0x0Eu /* u16 */
#define VIRTIO_PCI_QUEUE_NOTIFY   0x10u /* u16 */
#define VIRTIO_PCI_STATUS         0x12u /* u8 */
#define VIRTIO_PCI_ISR            0x13u /* u8, read to acknowledge */
#define VIRTIO_NET_CONFIG         0x14u /* mac[6], status u16 at +6 */

#define VIRTIO_STATUS_ACKNOWLEDGE 1u
#define VIRTIO_STATUS_DRIVER      2u
#define VIRTIO_STATUS_DRIVER_OK   4u
#define VIRTIO_STATUS_FAILED      128u

#define VIRTIO_NET_F_MAC    (1u << 5)
#define VIRTIO_NET_F_STATUS (1u << 16)
#define VIRTIO_NET_S_LINK_UP 1u

#define VRING_DESC_F_WRITE 2u
#define VRING_AVAIL_F_NO_INTERRUPT 1u

#define PAGE_SIZE 4096u
/* Bounded polling, same order of magnitude as virtio_blk: seconds
 * on real hardware, far beyond QEMU latency. The bound exists so a
 * wedged device errors instead of hanging the kernel. */
#define VIRTIO_POLL_LIMIT 10000000u

static void io_barrier(void)
{
    __asm__ volatile("mfence" ::: "memory");
}

/* Volatile byte loops: no implicit memcpy/memset in freestanding
 * builds, and bounce buffers are DMA memory the compiler must not
 * cache or optimise away. */
static void copy_bytes(volatile uint8_t *dst, const uint8_t *src, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        dst[i] = src[i];
}
static void zero_mem(void *ptr, uint32_t n)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    for (uint32_t i = 0; i < n; i++)
        p[i] = 0;
}

static void virtio_net_fail(uint16_t io_base)
{
    uint8_t status = hal_inb((uint16_t)(io_base + VIRTIO_PCI_STATUS));
    hal_outb((uint16_t)(io_base + VIRTIO_PCI_STATUS),
             (uint8_t)(status | VIRTIO_STATUS_FAILED));
}

/* Point a queue struct at its slice of the DMA allocation. */
static void queue_setup(vnet_queue_t *q, uint16_t qsize, uint64_t pa,
                        uint8_t *virt)
{
    q->size = qsize;
    q->avail_idx = 0;
    q->last_used_idx = 0;
    q->pa = pa;
    q->desc = (vnet_desc_t *)virt;
    q->avail = (vnet_avail_t *)(virt + 16u * (uint32_t)qsize);
    uint32_t desc_avail = 16u * (uint32_t)qsize + 4u + 2u * (uint32_t)qsize;
    uint32_t used_off = (desc_avail + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u);
    q->used = (vnet_used_t *)(virt + used_off);
    q->avail->flags = VRING_AVAIL_F_NO_INTERRUPT; /* polling driver */
    q->avail->idx = 0;
    q->used->idx = 0;
}

static uint16_t queue_num(virtio_net_t *vn, uint16_t sel)
{
    hal_outw((uint16_t)(vn->io_base + VIRTIO_PCI_QUEUE_SEL), sel);
    return hal_inw((uint16_t)(vn->io_base + VIRTIO_PCI_QUEUE_NUM));
}

static void queue_publish_pfn(virtio_net_t *vn, uint16_t sel, uint64_t pa)
{
    hal_outw((uint16_t)(vn->io_base + VIRTIO_PCI_QUEUE_SEL), sel);
    io_barrier();
    hal_outl((uint16_t)(vn->io_base + VIRTIO_PCI_QUEUE_PFN),
             (uint32_t)(pa >> 12));
}

/* (Re-)post RX descriptor `id` to the device. */
static void rx_post(virtio_net_t *vn, uint32_t id)
{
    vnet_queue_t *q = &vn->rxq;
    q->desc[id].addr = vn->rx_buf_pa + (uint64_t)id * VIRTIO_NET_BUF_SIZE;
    q->desc[id].len = VIRTIO_NET_BUF_SIZE;
    q->desc[id].flags = VRING_DESC_F_WRITE;
    q->desc[id].next = 0;
    io_barrier();
    volatile uint16_t *ring = (volatile uint16_t *)(q->avail + 1);
    ring[q->avail_idx % q->size] = (uint16_t)id;
    io_barrier();
    q->avail_idx = (uint16_t)(q->avail_idx + 1u);
    q->avail->idx = q->avail_idx;
    io_barrier();
    hal_outw((uint16_t)(vn->io_base + VIRTIO_PCI_QUEUE_NOTIFY), 0);
}

int virtio_net_init(virtio_net_t *vn, const pci_device_t *pci,
                    uint64_t (*alloc_contig_frames)(uint32_t n, void *ctx),
                    void *(*phys_to_virt)(uint64_t pa, void *ctx),
                    void *ctx)
{
    if (vn == 0 || pci == 0 || alloc_contig_frames == 0
        || phys_to_virt == 0)
        return VIRTIO_NET_ERR_INVAL;
    if (pci->vendor != VIRTIO_NET_VENDOR_ID)
        return VIRTIO_NET_ERR_NODEV;
    if (pci->device == VIRTIO_NET_DEVICE_ID_MODERN)
        return VIRTIO_NET_ERR_UNSUPP; /* modern transport not implemented */
    if (pci->device != VIRTIO_NET_DEVICE_ID)
        return VIRTIO_NET_ERR_NODEV;

    pci_bar_t bar0;
    if (pci_bar_decode(pci->bar[0], pci->bar[1], &bar0) != 0
        || !bar0.is_io || bar0.addr == 0 || bar0.addr > 0xFFFFu - 0x20u)
        return VIRTIO_NET_ERR_UNSUPP; /* legacy needs the I/O BAR */
    uint16_t io_base = (uint16_t)bar0.addr;

    zero_mem(vn, (uint32_t)sizeof(*vn));
    vn->io_base = io_base;

    pci_enable_bus_master(pci);

    /* Legacy initialisation sequence. */
    hal_outb((uint16_t)(io_base + VIRTIO_PCI_STATUS), 0); /* reset */
    uint32_t spins = 0;
    while (hal_inb((uint16_t)(io_base + VIRTIO_PCI_STATUS)) != 0) {
        if (++spins > VIRTIO_POLL_LIMIT)
            return VIRTIO_NET_ERR_TIMEOUT;
        hal_pause();
    }
    hal_outb((uint16_t)(io_base + VIRTIO_PCI_STATUS),
             (uint8_t)VIRTIO_STATUS_ACKNOWLEDGE);
    hal_outb((uint16_t)(io_base + VIRTIO_PCI_STATUS),
             (uint8_t)(VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER));

    uint32_t host_features =
        hal_inl((uint16_t)(io_base + VIRTIO_PCI_HOST_FEATURES));
    /* Accept MAC + link status only. In particular NOT MRG_RXBUF
     * (keeps the 10-byte header), NOT CSUM/GSO (software checksums),
     * NOT CTRL_VQ (no control queue to set up). */
    uint32_t guest_features = host_features
                            & (VIRTIO_NET_F_MAC | VIRTIO_NET_F_STATUS);
    hal_outl((uint16_t)(io_base + VIRTIO_PCI_GUEST_FEATURES),
             guest_features);
    vn->has_status = (guest_features & VIRTIO_NET_F_STATUS) != 0;

    if (guest_features & VIRTIO_NET_F_MAC) {
        for (int i = 0; i < 6; i++)
            vn->mac[i] = hal_inb((uint16_t)(io_base + VIRTIO_NET_CONFIG
                                            + (uint16_t)i));
    } else {
        /* No device MAC: fixed locally-administered address. */
        vn->mac[0] = 0x52; vn->mac[1] = 0x54; vn->mac[2] = 0x00;
        vn->mac[3] = 0x74; vn->mac[4] = 0x75; vn->mac[5] = 0x73;
    }

    uint16_t rx_qsize = queue_num(vn, 0);
    uint16_t tx_qsize = queue_num(vn, 1);
    if (rx_qsize == 0 || tx_qsize == 0) {
        virtio_net_fail(io_base);
        return VIRTIO_NET_ERR_NODEV;
    }
    if (rx_qsize > VIRTIO_NET_MAX_QUEUE
        || tx_qsize > VIRTIO_NET_MAX_QUEUE) {
        virtio_net_fail(io_base);
        return VIRTIO_NET_ERR_UNSUPP; /* cannot negotiate down (legacy) */
    }
    vn->rx_bufs = rx_qsize < VIRTIO_NET_RX_BUFS ? rx_qsize
                                                : VIRTIO_NET_RX_BUFS;

    uint32_t rxq_pages = virtio_net_queue_pages(rx_qsize);
    uint32_t txq_pages = virtio_net_queue_pages(tx_qsize);
    uint32_t rxbuf_pages = (vn->rx_bufs * VIRTIO_NET_BUF_SIZE
                            + PAGE_SIZE - 1u) / PAGE_SIZE;
    /* One allocation: RX ring, TX ring, RX buffers, TX buffer page.
     * Single alloc = no partial-failure leak. */
    uint32_t total_pages = rxq_pages + txq_pages + rxbuf_pages + 1u;
    uint64_t pa = alloc_contig_frames(total_pages, ctx);
    if (pa == 0 || (pa & (PAGE_SIZE - 1u)) != 0
        || (pa >> 12) > 0xFFFFFFFFull) {
        virtio_net_fail(io_base);
        return VIRTIO_NET_ERR_NOMEM;
    }
    uint8_t *virt = (uint8_t *)phys_to_virt(pa, ctx);
    if (virt == 0) {
        virtio_net_fail(io_base);
        return VIRTIO_NET_ERR_NOMEM; /* frames leak: no free callback */
    }
    zero_mem(virt, total_pages * PAGE_SIZE);

    uint32_t off = 0;
    queue_setup(&vn->rxq, rx_qsize, pa + off, virt + off);
    off += rxq_pages * PAGE_SIZE;
    queue_setup(&vn->txq, tx_qsize, pa + off, virt + off);
    off += txq_pages * PAGE_SIZE;
    vn->rx_buf_pa = pa + off;
    vn->rx_buf = virt + off;
    off += rxbuf_pages * PAGE_SIZE;
    vn->tx_buf_pa = pa + off;
    vn->tx_buf = virt + off;

    queue_publish_pfn(vn, 0, vn->rxq.pa);
    queue_publish_pfn(vn, 1, vn->txq.pa);

    hal_outb((uint16_t)(io_base + VIRTIO_PCI_STATUS),
             (uint8_t)(VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER
                       | VIRTIO_STATUS_DRIVER_OK));
    vn->present = 1;

    /* Pre-post RX buffers only after DRIVER_OK, then notify once
     * per buffer (rx_post notifies; cheap and unambiguous). */
    for (uint32_t i = 0; i < vn->rx_bufs; i++)
        rx_post(vn, i);
    return VIRTIO_NET_OK;
}

int virtio_net_tx(virtio_net_t *vn, const uint8_t *frame, uint32_t len)
{
    if (vn == 0 || frame == 0 || !vn->present)
        return VIRTIO_NET_ERR_INVAL;
    if (vn->broken)
        return VIRTIO_NET_ERR_IO;
    if (len < 14u || len > VIRTIO_NET_MAX_FRAME)
        return VIRTIO_NET_ERR_INVAL;

    zero_mem(vn->tx_buf, VIRTIO_NET_HDR_SIZE); /* no offload flags */
    copy_bytes(vn->tx_buf + VIRTIO_NET_HDR_SIZE, frame, len);

    vnet_queue_t *q = &vn->txq;
    q->desc[0].addr = vn->tx_buf_pa;
    q->desc[0].len = VIRTIO_NET_HDR_SIZE + len;
    q->desc[0].flags = 0;
    q->desc[0].next = 0;
    io_barrier();
    volatile uint16_t *ring = (volatile uint16_t *)(q->avail + 1);
    ring[q->avail_idx % q->size] = 0; /* head descriptor */
    io_barrier();
    q->avail_idx = (uint16_t)(q->avail_idx + 1u);
    q->avail->idx = q->avail_idx;
    io_barrier();
    hal_outw((uint16_t)(vn->io_base + VIRTIO_PCI_QUEUE_NOTIFY), 1);

    uint32_t spins = 0;
    while (q->used->idx == q->last_used_idx) {
        if (++spins > VIRTIO_POLL_LIMIT) {
            vn->broken = 1; /* late completion would corrupt reuse */
            return VIRTIO_NET_ERR_TIMEOUT;
        }
        hal_pause();
    }
    io_barrier();
    const volatile vnet_used_elem_t *used_ring =
        (const volatile vnet_used_elem_t *)(q->used + 1);
    uint32_t elem_id = used_ring[q->last_used_idx % q->size].id;
    q->last_used_idx = (uint16_t)(q->last_used_idx + 1u);
    (void)hal_inb((uint16_t)(vn->io_base + VIRTIO_PCI_ISR)); /* ack */
    if (elem_id != 0) {
        vn->broken = 1;
        return VIRTIO_NET_ERR_IO;
    }
    vn->tx_packets++;
    return VIRTIO_NET_OK;
}

int virtio_net_rx_poll(virtio_net_t *vn, uint8_t *buf, uint32_t cap)
{
    if (vn == 0 || buf == 0 || cap == 0 || !vn->present)
        return VIRTIO_NET_ERR_INVAL;
    if (vn->broken)
        return VIRTIO_NET_ERR_IO;

    vnet_queue_t *q = &vn->rxq;
    /* Bounded drain of invalid frames per call so a flood of junk
     * cannot starve the caller; valid frame returns immediately. */
    for (uint32_t guard = 0; guard < VIRTIO_NET_RX_BUFS + 8u; guard++) {
        if (q->used->idx == q->last_used_idx)
            return 0; /* nothing queued */
        io_barrier();
        const volatile vnet_used_elem_t *used_ring =
            (const volatile vnet_used_elem_t *)(q->used + 1);
        uint32_t id = used_ring[q->last_used_idx % q->size].id;
        uint32_t len = used_ring[q->last_used_idx % q->size].len;
        q->last_used_idx = (uint16_t)(q->last_used_idx + 1u);
        (void)hal_inb((uint16_t)(vn->io_base + VIRTIO_PCI_ISR)); /* ack */

        if (id >= vn->rx_bufs) {
            vn->broken = 1; /* device wrote outside our descriptors */
            return VIRTIO_NET_ERR_IO;
        }
        const volatile uint8_t *pkt =
            vn->rx_buf + id * VIRTIO_NET_BUF_SIZE;
        uint32_t frame_len = 0;
        int valid = len >= VIRTIO_NET_HDR_SIZE + 14u
                 && len <= VIRTIO_NET_BUF_SIZE
                 && pkt[1] == 0; /* gso_type: none negotiated */
        if (valid) {
            frame_len = len - VIRTIO_NET_HDR_SIZE;
            if (frame_len > cap)
                valid = 0; /* drop, never truncate */
        }
        if (!valid) {
            vn->rx_dropped++;
            rx_post(vn, id);
            continue;
        }
        for (uint32_t i = 0; i < frame_len; i++)
            buf[i] = pkt[VIRTIO_NET_HDR_SIZE + i];
        rx_post(vn, id);
        vn->rx_packets++;
        return (int)frame_len;
    }
    return 0; /* only junk this round; caller polls again */
}

int virtio_net_present(const virtio_net_t *vn)
{
    return vn != 0 && vn->present && !vn->broken;
}

void virtio_net_mac(const virtio_net_t *vn, uint8_t out[6])
{
    for (int i = 0; i < 6; i++)
        out[i] = vn ? vn->mac[i] : 0;
}

int virtio_net_link_up(virtio_net_t *vn)
{
    if (!virtio_net_present(vn))
        return 0;
    if (!vn->has_status)
        return 1; /* no status feature: assume up */
    uint16_t status = hal_inw((uint16_t)(vn->io_base + VIRTIO_NET_CONFIG + 6u));
    return (status & VIRTIO_NET_S_LINK_UP) != 0;
}
