/* NVMe polling block driver. See nvme.h for scope and limits.
 * Register/queue layout follows the NVMe base spec: controller
 * registers at BAR0 (CAP 0x00, VS 0x08, CC 0x14, CSTS 0x1C,
 * AQA 0x24, ASQ 0x28, ACQ 0x30, doorbells from 0x1000 spaced by
 * CAP.DSTRD), SQE 64 B / CQE 16 B with phase-bit completion. */
#include "nvme.h"
#include "hal.h"
#include "log.h"

/* Kernel services (same convention as ahci.c). */
uint64_t frames_alloc_contiguous(uint32_t n);
void *phys_ptr(uint64_t pa);
void *kernel_mmio_map(uint64_t pa, uint64_t size);

#define REG_CAP  0x00u
#define REG_VS   0x08u
#define REG_CC   0x14u
#define REG_CSTS 0x1Cu
#define REG_AQA  0x24u
#define REG_ASQ  0x28u
#define REG_ACQ  0x30u
#define REG_DOORBELL 0x1000u

#define CAP_MQES_MASK 0xFFFFu
#define CAP_DSTRD_SHIFT 32u /* in the 64-bit CAP */
#define CAP_MPSMIN_SHIFT 48u
#define CC_EN (1u << 0)
#define CSTS_RDY (1u << 0)
#define CSTS_CFS (1u << 1)

#define SPIN_LIMIT 20000000u

typedef struct {
    uint64_t sq_pa, cq_pa;
    uint32_t tail, head, phase;
    uint32_t qid;
} queue_t;

static struct {
    int present;
    int broken;
    volatile uint32_t *regs;
    uint32_t doorbell_stride; /* bytes */
    queue_t admin, io;
    uint64_t bounce_pa; /* 8 KiB DMA bounce */
    uint64_t identify_pa; /* 4 KiB identify buffer */
    uint64_t sectors;
    char model[NVME_MODEL_MAX + 1];
    uint16_t next_cid;
    uint32_t chunk_sectors; /* MDTS-clamped, <= NVME_CHUNK_SECTORS */
} g;

static uint32_t reg_read(uint32_t off) { return g.regs[off / 4]; }
static void reg_write(uint32_t off, uint32_t v) { g.regs[off / 4] = v; }
static uint64_t reg_read64(uint32_t off)
{
    return (uint64_t)reg_read(off) | ((uint64_t)reg_read(off + 4) << 32);
}
static void reg_write64(uint32_t off, uint64_t v)
{
    reg_write(off, (uint32_t)v);
    reg_write(off + 4, (uint32_t)(v >> 32));
}

static void zero_bytes(void *dst, uint64_t n)
{
    volatile uint8_t *d = dst;
    while (n--)
        *d++ = 0;
}
static void copy_bytes(void *dst, const void *src, uint64_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    while (n--)
        *d++ = *s++;
}

/* Submit one SQE and poll its completion. 0 ok, BLOCK_ERR_*. */
static int submit(queue_t *q, const nvme_sqe_t *sqe)
{
    if (g.broken)
        return BLOCK_ERR_IO;
    nvme_sqe_t *sq = phys_ptr(q->sq_pa);
    nvme_cqe_t *cq = phys_ptr(q->cq_pa);
    copy_bytes(&sq[q->tail], sqe, sizeof(*sqe));
    __asm__ volatile("" ::: "memory");
    q->tail = (q->tail + 1) % NVME_QUEUE_DEPTH;
    reg_write(nvme_doorbell_offset(g.doorbell_stride, q->qid, 0),
              q->tail);
    uint32_t spin = 0;
    while (nvme_cqe_phase(&cq[q->head]) != (int)q->phase) {
        if (++spin > SPIN_LIMIT) {
            g.broken = 1; /* late DMA must not corrupt reuse */
            klog(LOG_ERROR, "nvme", "command timeout qid=%u",
                 (uint64_t)q->qid);
            return BLOCK_ERR_TIMEOUT;
        }
        hal_pause();
    }
    uint32_t status = nvme_cqe_status(&cq[q->head]);
    q->head++;
    if (q->head == NVME_QUEUE_DEPTH) {
        q->head = 0;
        q->phase ^= 1u;
    }
    reg_write(nvme_doorbell_offset(g.doorbell_stride, q->qid, 1),
              q->head);
    if (status != 0) {
        klog(LOG_ERROR, "nvme", "command status=%x qid=%u",
             (uint64_t)status, (uint64_t)q->qid);
        return BLOCK_ERR_IO;
    }
    return BLOCK_OK;
}

static uint16_t next_cid(void)
{
    g.next_cid = (uint16_t)(g.next_cid + 1);
    if (g.next_cid == 0)
        g.next_cid = 1;
    return g.next_cid;
}

static int admin_identify(uint32_t cns, uint32_t nsid)
{
    nvme_sqe_t e;
    zero_bytes(&e, sizeof(e));
    e.dw[0] = NVME_ADMIN_IDENTIFY | ((uint32_t)next_cid() << 16);
    e.dw[1] = nsid;
    e.dw[6] = (uint32_t)g.identify_pa;
    e.dw[7] = (uint32_t)(g.identify_pa >> 32);
    e.dw[10] = cns;
    zero_bytes(phys_ptr(g.identify_pa), 4096);
    return submit(&g.admin, &e);
}

static int nvme_rw(void *ctx, uint64_t lba, uint32_t count, void *buf,
                   int is_write)
{
    (void)ctx;
    if (!g.present)
        return BLOCK_ERR_NODEV;
    if (count == 0)
        return BLOCK_OK;
    if (lba >= g.sectors || (uint64_t)count > g.sectors - lba)
        return BLOCK_ERR_RANGE;
    uint8_t *p = buf;
    while (count) {
        uint32_t max_chunk = g.chunk_sectors ? g.chunk_sectors
                                             : NVME_CHUNK_SECTORS;
        uint32_t chunk = count > max_chunk ? max_chunk : count;
        uint32_t bytes = chunk * BLOCK_SECTOR_SIZE;
        if (is_write)
            copy_bytes(phys_ptr(g.bounce_pa), p, bytes);
        nvme_sqe_t e;
        /* PRP2 only when the transfer crosses into the second
         * page of the bounce buffer (chunk > 8 sectors). */
        uint64_t prp2 = bytes > 4096 ? g.bounce_pa + 4096 : 0;
        nvme_sqe_rw(&e, is_write, next_cid(), 1, lba, chunk,
                    g.bounce_pa, prp2);
        int rc = submit(&g.io, &e);
        if (rc != BLOCK_OK)
            return rc;
        if (!is_write)
            copy_bytes(p, phys_ptr(g.bounce_pa), bytes);
        p += bytes;
        lba += chunk;
        count -= chunk;
    }
    return BLOCK_OK;
}
static int nvme_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    return nvme_rw(ctx, lba, count, buf, 0);
}
static int nvme_write(void *ctx, uint64_t lba, uint32_t count,
                      const void *buf)
{
    return nvme_rw(ctx, lba, count, (void *)buf, 1);
}
static int nvme_flush(void *ctx)
{
    (void)ctx;
    if (!g.present)
        return BLOCK_ERR_NODEV;
    nvme_sqe_t e;
    zero_bytes(&e, sizeof(e));
    e.dw[0] = NVME_IO_FLUSH | ((uint32_t)next_cid() << 16);
    e.dw[1] = 1; /* NSID */
    return submit(&g.io, &e);
}

int nvme_present(void) { return g.present; }
const char *nvme_model(void) { return g.model; }
uint64_t nvme_sectors(void) { return g.sectors; }

int nvme_init(blockdev_t *out)
{
    if (!out)
        return BLOCK_ERR_INVAL;
    if (g.present) {
        out->ctx = NULL;
        out->sector_count = g.sectors;
        out->read = nvme_read;
        out->write = nvme_write;
        out->flush = nvme_flush;
        return BLOCK_OK;
    }
    static pci_device_t devs[32];
    int n = pci_scan(devs, 32);
    const pci_device_t *dev = NULL;
    for (int i = 0; i < n; i++) {
        if (devs[i].class_code == NVME_PCI_CLASS &&
            devs[i].subclass == NVME_PCI_SUBCLASS &&
            devs[i].prog_if == NVME_PCI_PROG_IF) {
            dev = &devs[i];
            break;
        }
    }
    if (!dev)
        return BLOCK_ERR_NODEV;
    pci_bar_t bar;
    if (pci_bar_decode(dev->bar[0], dev->bar[1], &bar) != 0 ||
        bar.is_io || bar.addr == 0)
        return BLOCK_ERR_UNSUPP;
    pci_enable_bus_master(dev);
    void *regs = kernel_mmio_map(bar.addr, 0x2000);
    if (!regs)
        return BLOCK_ERR_NOMEM;
    g.regs = regs;
    uint64_t cap = reg_read64(REG_CAP);
    if (((cap >> CAP_MPSMIN_SHIFT) & 0xFu) != 0)
        return BLOCK_ERR_UNSUPP; /* needs >4 KiB host pages */
    if ((cap & CAP_MQES_MASK) + 1 < NVME_QUEUE_DEPTH)
        return BLOCK_ERR_UNSUPP;
    if (!((cap >> 37) & 1u))
        return BLOCK_ERR_UNSUPP; /* CAP.CSS: no NVM command set */
    g.doorbell_stride = 4u << ((cap >> CAP_DSTRD_SHIFT) & 0xFu);
    /* Review: doorbells live at 0x1000 + n*stride; with DSTRD>0
     * they fall outside the initial 8 KiB window. Remap the full
     * register space the doorbells need (first VA leaked, safe). */
    if (nvme_mmio_size(g.doorbell_stride) > 0x2000) {
        regs = kernel_mmio_map(bar.addr,
                               nvme_mmio_size(g.doorbell_stride));
        if (!regs)
            return BLOCK_ERR_NOMEM;
        g.regs = regs;
    }
    g.chunk_sectors = NVME_CHUNK_SECTORS;

    /* DMA memory: admin SQ/CQ, I/O SQ/CQ, bounce (2 pages),
     * identify (1 page). Contiguous allocation, page aligned. */
    uint64_t dma = frames_alloc_contiguous(7);
    if (!dma)
        return BLOCK_ERR_NOMEM;
    g.admin.sq_pa = dma;
    g.admin.cq_pa = dma + 4096;
    g.io.sq_pa = dma + 2 * 4096;
    g.io.cq_pa = dma + 3 * 4096;
    g.bounce_pa = dma + 4 * 4096;
    g.identify_pa = dma + 6 * 4096;
    g.admin.qid = 0;
    g.io.qid = 1;
    g.admin.phase = 1;
    g.io.phase = 1;

    /* Disable, wait ready=0, program admin queues, enable. */
    reg_write(REG_CC, reg_read(REG_CC) & ~CC_EN);
    uint32_t spin = 0;
    while (reg_read(REG_CSTS) & CSTS_RDY) {
        if (++spin > SPIN_LIMIT)
            return BLOCK_ERR_TIMEOUT;
        hal_pause();
    }
    reg_write(REG_AQA, ((NVME_QUEUE_DEPTH - 1) << 16) |
                           (NVME_QUEUE_DEPTH - 1));
    reg_write64(REG_ASQ, g.admin.sq_pa);
    reg_write64(REG_ACQ, g.admin.cq_pa);
    /* CC: IOSQES=6 (64B), IOCQES=4 (16B), MPS=0 (4KiB), CSS=0. */
    reg_write(REG_CC, CC_EN | (6u << 16) | (4u << 20));
    spin = 0;
    while (!(reg_read(REG_CSTS) & CSTS_RDY)) {
        if (reg_read(REG_CSTS) & CSTS_CFS)
            return BLOCK_ERR_IO;
        if (++spin > SPIN_LIMIT)
            return BLOCK_ERR_TIMEOUT;
        hal_pause();
    }

    if (admin_identify(1, 0) != BLOCK_OK) /* controller */
        return BLOCK_ERR_IO;
    nvme_identify_model(phys_ptr(g.identify_pa), g.model);
    /* MDTS (byte 77): clamp transfers to the controller limit. */
    g.chunk_sectors = nvme_mdts_chunk_sectors(
        ((const uint8_t *)phys_ptr(g.identify_pa))[77]);
    if (g.chunk_sectors == 0)
        return BLOCK_ERR_UNSUPP;
    if (admin_identify(0, 1) != BLOCK_OK) /* namespace 1 */
        return BLOCK_ERR_IO;
    const uint8_t *ns = phys_ptr(g.identify_pa);
    g.sectors = nvme_identify_nsze(ns);
    if (g.sectors == 0 || nvme_identify_lba_size(ns) != 512)
        return BLOCK_ERR_UNSUPP;

    /* Create I/O completion queue, then submission queue. */
    nvme_sqe_t e;
    zero_bytes(&e, sizeof(e));
    e.dw[0] = NVME_ADMIN_CREATE_CQ | ((uint32_t)next_cid() << 16);
    e.dw[6] = (uint32_t)g.io.cq_pa;
    e.dw[7] = (uint32_t)(g.io.cq_pa >> 32);
    e.dw[10] = ((NVME_QUEUE_DEPTH - 1) << 16) | 1u; /* size, QID */
    e.dw[11] = 1u; /* PC=1, IEN=0 (polling) */
    if (submit(&g.admin, &e) != BLOCK_OK)
        return BLOCK_ERR_IO;
    zero_bytes(&e, sizeof(e));
    e.dw[0] = NVME_ADMIN_CREATE_SQ | ((uint32_t)next_cid() << 16);
    e.dw[6] = (uint32_t)g.io.sq_pa;
    e.dw[7] = (uint32_t)(g.io.sq_pa >> 32);
    e.dw[10] = ((NVME_QUEUE_DEPTH - 1) << 16) | 1u;
    e.dw[11] = (1u << 16) | 1u; /* CQID=1, PC=1 */
    if (submit(&g.admin, &e) != BLOCK_OK)
        return BLOCK_ERR_IO;

    g.present = 1;
    klog(LOG_INFO, "nvme", "model=%s sectors=%u version=%x",
         g.model, g.sectors, (uint64_t)reg_read(REG_VS));
    out->ctx = NULL;
    out->sector_count = g.sectors;
    out->read = nvme_read;
    out->write = nvme_write;
    out->flush = nvme_flush;
    return BLOCK_OK;
}
