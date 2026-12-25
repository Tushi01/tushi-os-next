/* AHCI (SATA) block driver, polling, one disk. See ahci.h for the
 * design choices and limits (slot 0 only, 64 KiB bounce buffer,
 * timeout poisons the device, TFES triggers one COMRESET recovery).
 *
 * Register layout and sequences follow the AHCI 1.3.1 spec:
 * generic HBA registers at ABAR+0x00, port registers at
 * ABAR+0x100+port*0x80 (sections 3.1/3.3), command list / FIS
 * receive / command table formats (4.2), port start/stop (10.3),
 * error recovery and COMRESET (6.2.2, 10.4.2). ATA commands and
 * IDENTIFY parsing follow ACS (READ/WRITE DMA EXT, FLUSH CACHE EXT,
 * IDENTIFY DEVICE). */
#include "ahci.h"
#include "hal.h"
#include "log.h"

/* Kernel services. Declared here instead of including kernel.h:
 * drivers/ headers do not include it (virtio_blk.h takes callbacks
 * for the same services; this driver is a singleton with a fixed
 * API, so it binds to the kernel globals directly). Signatures must
 * match kernel/kernel.h; kernel_mmio_map is added by the integrator
 * and returns a UC/NX mapping of `size` bytes at `pa`, or NULL. */
uint64_t frames_alloc_contiguous(uint32_t n); /* zeroed DMA frames */
void *phys_ptr(uint64_t pa);                  /* direct-map pointer */
void *kernel_mmio_map(uint64_t pa, uint64_t size);

/* Generic HBA registers (offsets from ABAR). */
#define HBA_CAP   0x00u /* capabilities */
#define HBA_GHC   0x04u /* global host control */
#define HBA_IS    0x08u /* interrupt status (write-1-to-clear) */
#define HBA_PI    0x0Cu /* ports implemented */
#define HBA_VS    0x10u /* version */

#define CAP_NP_MASK  0x1Fu        /* number of ports - 1 */
#define CAP_S64A     (1u << 31)   /* 64-bit DMA addressing */
#define GHC_HR       (1u << 0)    /* HBA reset (self-clearing) */
#define GHC_IE       (1u << 1)    /* interrupt enable */
#define GHC_AE       (1u << 31)   /* AHCI enable */

/* Port registers (offsets from ABAR + 0x100 + port * 0x80). */
#define PX_CLB   0x00u /* command list base (1 KiB aligned) */
#define PX_CLBU  0x04u
#define PX_FB    0x08u /* FIS receive base (256-byte aligned) */
#define PX_FBU   0x0Cu
#define PX_IS    0x10u /* interrupt status (write-1-to-clear) */
#define PX_IE    0x14u /* interrupt enable */
#define PX_CMD   0x18u /* command and status */
#define PX_TFD   0x20u /* task file data (shadow status/error) */
#define PX_SIG   0x24u /* device signature */
#define PX_SSTS  0x28u /* SATA status (SCR0) */
#define PX_SCTL  0x2Cu /* SATA control (SCR2) */
#define PX_SERR  0x30u /* SATA error (SCR1, write-1-to-clear) */
#define PX_SACT  0x34u /* SATA active (NCQ; must stay 0 here) */
#define PX_CI    0x38u /* command issue (write-1-to-set) */

#define PX_IS_TFES  (1u << 30) /* task file error status */
#define PX_CMD_ST   (1u << 0)  /* start command list engine */
#define PX_CMD_SUD  (1u << 1)  /* spin-up device */
#define PX_CMD_POD  (1u << 2)  /* power on device */
#define PX_CMD_FRE  (1u << 4)  /* FIS receive enable */
#define PX_CMD_FR   (1u << 14) /* FIS receive running (RO) */
#define PX_CMD_CR   (1u << 15) /* command list running (RO) */
#define PX_CMD_ATAPI (1u << 24)
#define PX_TFD_ERR  (1u << 0)  /* status ERR */
#define PX_TFD_DRQ  (1u << 3)  /* status DRQ */
#define PX_TFD_BSY  (1u << 7)  /* status BSY */
#define PX_SSTS_DET_MASK 0xFu
#define PX_SSTS_DET_OK   3u    /* device present, Phy comm up */
#define PX_SCTL_DET_MASK 0xFu
#define PX_SCTL_DET_RESET 1u   /* COMRESET */

#define AHCI_ABAR_MAP_BYTES 0x2000u /* generic + 32 ports = 0x1100 */

/* DMA layout inside one contiguous allocation (frame aligned, so
 * every sub-alignment below holds): command list (32 headers x 32 B
 * = 1 KiB, 1 KiB aligned), FIS receive area (256 B), command table
 * for slot 0 (128 B header + 1 PRDT entry, 128 B aligned), then the
 * bounce buffer on its own page boundary. */
#define DMA_PAGE_SIZE   4096u
#define DMA_CLB_OFF     0u
#define DMA_FB_OFF      1024u
#define DMA_TABLE_OFF   1280u
#define DMA_BOUNCE_OFF  DMA_PAGE_SIZE
#define DMA_PAGES       (1u + AHCI_BOUNCE_BYTES / DMA_PAGE_SIZE) /* 17 */

/* Bounded polling, same order as virtio_blk: each iteration is an
 * uncacheable MMIO read plus a pause, so 10M iterations is seconds
 * on real hardware (enough for spin-up and FLUSH CACHE EXT) and far
 * beyond QEMU latency. The bound exists so a wedged device errors
 * instead of hanging the kernel. */
#define AHCI_POLL_LIMIT 10000000u
/* Signature wait after DET=3: the initial D2H FIS should already
 * have arrived; this only covers a slow device. */
#define AHCI_SIG_POLL_LIMIT 1000000u
/* COMRESET must be held at least 1 ms (AHCI spec 10.4.2). There is
 * no calibrated delay service to call from here, so spin: 200k
 * pauses is several ms on any x86-64 (pause is tens of cycles). */
#define AHCI_COMRESET_SPINS 200000u

typedef struct {
    int present;  /* ahci_init succeeded */
    int broken;   /* timeout / failed recovery: all calls fail IO */
    uint64_t abar_pa;       /* ABAR physical base (claimed check) */
    volatile uint8_t *abar; /* HBA MMIO base (UC mapping) */
    volatile uint8_t *port; /* port register base inside abar */
    uint32_t port_no;
    uint64_t dma_pa;   /* kept across failed init attempts (reuse) */
    uint8_t *dma;      /* direct-map VA of dma_pa */
    uint64_t sectors;
    char model[AHCI_MODEL_MAX + 1];
} ahci_state_t;

#define AHCI_MAX_DEVS 4
static ahci_state_t g_devs[AHCI_MAX_DEVS];
static int g_dev_count;
/* Ports already attempted (success OR failure): a failed candidate
 * must not be retried forever, blocking later disks (review M9). */
static struct { uint64_t abar_pa; uint32_t port_no; } g_claimed[8];
static int g_claimed_count;

/* Full memory barrier: orders command list / table / bounce writes
 * before the PxCI write that hands them to the HBA, and PxCI reads
 * before bounce reads after completion. Same choice as virtio_blk. */
static void io_barrier(void)
{
    __asm__ volatile("mfence" ::: "memory");
}

static uint32_t rd32(const volatile uint8_t *base, uint32_t off)
{
    return *(const volatile uint32_t *)(base + off);
}

static void wr32(volatile uint8_t *base, uint32_t off, uint32_t value)
{
    *(volatile uint32_t *)(base + off) = value;
}

/* Volatile byte loops: no implicit memcpy/memset in freestanding
 * builds (same convention as virtio_blk.c), and the bounce buffer is
 * DMA memory the compiler must not cache or optimise away. */
static void copy_to_bounce(ahci_state_t *dev, const uint8_t *src, uint32_t n)
{
    volatile uint8_t *dst = dev->dma + DMA_BOUNCE_OFF;
    for (uint32_t i = 0; i < n; i++)
        dst[i] = src[i];
}

static void copy_from_bounce(ahci_state_t *dev, uint8_t *dst, uint32_t n)
{
    const volatile uint8_t *src = dev->dma + DMA_BOUNCE_OFF;
    for (uint32_t i = 0; i < n; i++)
        dst[i] = src[i];
}

static void zero_dma(ahci_state_t *dev, uint32_t off, uint32_t n)
{
    volatile uint8_t *p = dev->dma + off;
    for (uint32_t i = 0; i < n; i++)
        p[i] = 0;
}

/* Poll until (reg & mask) == want, bounded. 0 ok, -1 timeout. */
static int wait_reg(const volatile uint8_t *base, uint32_t off,
                    uint32_t mask, uint32_t want, uint32_t limit)
{
    for (uint32_t spins = 0;; spins++) {
        if ((rd32(base, off) & mask) == want)
            return 0;
        if (spins >= limit)
            return -1;
        hal_pause();
    }
}

static int wait_tfd_idle(const volatile uint8_t *port)
{
    /* BSY and DRQ both clear: device ready to accept a command. */
    return wait_reg(port, PX_TFD, PX_TFD_BSY | PX_TFD_DRQ, 0,
                    AHCI_POLL_LIMIT);
}

/* Stop the command list engine: clear ST, wait for CR to clear
 * (AHCI spec 10.3.1). FIS receive (FRE/FR) is left as-is. */
static int stop_cmd_engine(volatile uint8_t *port)
{
    uint32_t cmd = rd32(port, PX_CMD);
    if ((cmd & PX_CMD_ST) != 0)
        wr32(port, PX_CMD, cmd & ~PX_CMD_ST);
    return wait_reg(port, PX_CMD, PX_CMD_CR, 0, AHCI_POLL_LIMIT);
}

/* Stop FIS reception: clear FRE, wait for FR to clear. Only done at
 * init, before PxFB is (re)programmed; the HBA must not write FISes
 * to a base address that is about to change. */
static int stop_fis_receive(volatile uint8_t *port)
{
    uint32_t cmd = rd32(port, PX_CMD);
    if ((cmd & PX_CMD_FRE) != 0)
        wr32(port, PX_CMD, cmd & ~PX_CMD_FRE);
    return wait_reg(port, PX_CMD, PX_CMD_FR, 0, AHCI_POLL_LIMIT);
}

static void clear_port_errors(volatile uint8_t *abar,
                              volatile uint8_t *port, uint32_t port_no)
{
    wr32(port, PX_SERR, 0xFFFFFFFFu); /* write-1-to-clear */
    wr32(port, PX_IS, 0xFFFFFFFFu);
    wr32(abar, HBA_IS, 1u << port_no);
}

/* Start the port: FIS receive on, wait for the device to be ready,
 * clear stale error state, then command engine on (AHCI spec
 * 10.3.2). Caller has programmed PxCLB/PxFB and ensured PxCI and
 * PxSACT are 0. 0 ok, -1 timeout. */
static int start_port(volatile uint8_t *abar, volatile uint8_t *port,
                      uint32_t port_no)
{
    uint32_t cmd = rd32(port, PX_CMD);
    wr32(port, PX_CMD, cmd | PX_CMD_FRE);
    if (wait_tfd_idle(port) != 0)
        return -1;
    clear_port_errors(abar, port, port_no);
    cmd = rd32(port, PX_CMD);
    wr32(port, PX_CMD, cmd | PX_CMD_ST);
    return 0;
}

/* Error recovery after a task-file error (AHCI spec 6.2.2.1,
 * 10.4.2): stop the command engine, COMRESET the device, wait for
 * the link and for BSY/DRQ to clear, restart the engine. FIS
 * reception stays enabled throughout so the post-reset signature
 * FIS is captured and PxTFD tracks the device. Bounded everywhere;
 * on any timeout the device is poisoned. 0 recovered, -1 broken. */
static int recover_port(ahci_state_t *dev)
{
    volatile uint8_t *port = dev->port;
    int engine_stopped = stop_cmd_engine(port) == 0;

    uint32_t sctl = rd32(port, PX_SCTL);
    wr32(port, PX_SCTL,
         (sctl & ~PX_SCTL_DET_MASK) | PX_SCTL_DET_RESET);
    for (uint32_t i = 0; i < AHCI_COMRESET_SPINS; i++)
        hal_pause();
    wr32(port, PX_SCTL, sctl & ~PX_SCTL_DET_MASK);

    if (!engine_stopped
        && wait_reg(port, PX_CMD, PX_CMD_CR, 0, AHCI_POLL_LIMIT) != 0)
        goto broken;
    if (wait_reg(port, PX_SSTS, PX_SSTS_DET_MASK, PX_SSTS_DET_OK,
                 AHCI_POLL_LIMIT) != 0)
        goto broken;
    clear_port_errors(dev->abar, port, dev->port_no);
    /* COMRESET must have dropped any issued/active commands; if a
     * slot is still marked issued we cannot safely reuse slot 0. */
    if (rd32(port, PX_CI) != 0 || rd32(port, PX_SACT) != 0)
        goto broken;
    if (start_port(dev->abar, port, dev->port_no) != 0)
        goto broken;
    klog(LOG_WARN, "ahci", "port %u recovered after device error",
         (uint64_t)dev->port_no);
    return 0;
broken:
    dev->broken = 1;
    klog(LOG_ERROR, "ahci", "port %u recovery failed, device disabled",
         (uint64_t)dev->port_no);
    return -1;
}

/* Issue one command in slot 0 and poll for completion. `fis` is the
 * 20-byte Register H2D FIS; data (data_bytes > 0) moves between the
 * device and the bounce buffer, host-to-device iff is_write.
 * Returns BLOCK_OK or a negative BLOCK_ERR_*: TIMEOUT and failed
 * recovery poison the device (later calls fail BLOCK_ERR_IO); a
 * plain device error is propagated as BLOCK_ERR_IO after one
 * recovery attempt, and the command is NOT retried. */
static int ahci_submit(ahci_state_t *dev,
                       const uint8_t fis[AHCI_FIS_H2D_BYTES],
                       int is_write, uint32_t data_bytes)
{
    if (dev->broken)
        return BLOCK_ERR_IO;
    volatile uint8_t *port = dev->port;

    if (wait_tfd_idle(port) != 0) {
        dev->broken = 1; /* device wedged before we even issued */
        return BLOCK_ERR_TIMEOUT;
    }

    /* Command table: CFIS + one PRDT entry (or none for FLUSH). */
    zero_dma(dev, DMA_TABLE_OFF, 128u + (uint32_t)sizeof(ahci_prdt_entry_t));
    ahci_cmd_table_t *table =
        (ahci_cmd_table_t *)(dev->dma + DMA_TABLE_OFF);
    volatile uint8_t *cfis = table->cfis;
    for (uint32_t i = 0; i < AHCI_FIS_H2D_BYTES; i++)
        cfis[i] = fis[i];
    uint32_t prdtl = 0;
    if (data_bytes > 0) {
        if (ahci_prdt_encode(&table->prdt[0],
                             dev->dma_pa + DMA_BOUNCE_OFF,
                             data_bytes) != 0)
            return BLOCK_ERR_INVAL; /* caller bug: chunk too large */
        prdtl = 1;
    }

    /* Command header slot 0; the other 31 stay zeroed and are never
     * issued (PxCI only ever gets bit 0). */
    zero_dma(dev, DMA_CLB_OFF, (uint32_t)sizeof(ahci_cmd_header_t));
    volatile ahci_cmd_header_t *hdr =
        (volatile ahci_cmd_header_t *)(dev->dma + DMA_CLB_OFF);
    uint64_t table_pa = dev->dma_pa + DMA_TABLE_OFF;
    hdr->ctba = (uint32_t)(table_pa & 0xFFFFFFFFu);
    hdr->ctbau = (uint32_t)(table_pa >> 32);
    hdr->prdbc = 0;
    hdr->dw0 = ahci_cmd_header_dw0(AHCI_FIS_H2D_DWORDS, is_write, prdtl);

    clear_port_errors(dev->abar, port, dev->port_no);
    io_barrier();
    wr32(port, PX_CI, 1u); /* issue slot 0 */

    for (uint32_t spins = 0;; spins++) {
        if ((rd32(port, PX_CI) & 1u) == 0)
            break; /* HBA cleared the slot: command finished */
        /* On a task-file error the HBA may leave PxCI set; check
         * TFES periodically instead of waiting out the full bound. */
        if ((spins & 0x3FFu) == 0x3FFu
            && (rd32(port, PX_IS) & PX_IS_TFES) != 0) {
            uint32_t tfd = rd32(port, PX_TFD);
            klog(LOG_WARN, "ahci",
                 "port %u task file error, tfd=%x is=%x",
                 (uint64_t)dev->port_no, (uint64_t)tfd,
                 (uint64_t)rd32(port, PX_IS));
            (void)recover_port(dev); /* poisons dev if it fails */
            return BLOCK_ERR_IO;
        }
        if (spins >= AHCI_POLL_LIMIT) {
            /* Late DMA could still land in the bounce buffer, which
             * stays allocated; never reuse slot 0 after this. */
            dev->broken = 1;
            klog(LOG_ERROR, "ahci", "port %u command timeout",
                 (uint64_t)dev->port_no);
            return BLOCK_ERR_TIMEOUT;
        }
        hal_pause();
    }
    io_barrier();

    uint32_t is = rd32(port, PX_IS);
    uint32_t tfd = rd32(port, PX_TFD);
    if ((is & PX_IS_TFES) != 0 || (tfd & PX_TFD_ERR) != 0) {
        klog(LOG_WARN, "ahci", "port %u task file error, tfd=%x is=%x",
             (uint64_t)dev->port_no, (uint64_t)tfd, (uint64_t)is);
        if ((tfd & (PX_TFD_BSY | PX_TFD_DRQ)) != 0)
            (void)recover_port(dev); /* slot free but device not idle */
        else
            clear_port_errors(dev->abar, port, dev->port_no);
        return BLOCK_ERR_IO;
    }
    if (data_bytes > 0 && hdr->prdbc != data_bytes) {
        klog(LOG_WARN, "ahci", "port %u short transfer %u of %u bytes",
             (uint64_t)dev->port_no, (uint64_t)hdr->prdbc,
             (uint64_t)data_bytes);
        return BLOCK_ERR_IO;
    }
    return BLOCK_OK;
}

static int ahci_rw(void *ctx, uint64_t lba, uint32_t count, void *buf,
                   int is_write)
{
    ahci_state_t *dev = ctx;
    if (!dev || !dev->present)
        return BLOCK_ERR_INVAL;
    if (count == 0)
        return BLOCK_OK;
    if (buf == 0)
        return BLOCK_ERR_INVAL;
    if (lba > dev->sectors || (uint64_t)count > dev->sectors - lba)
        return BLOCK_ERR_RANGE;

    uint8_t *p = (uint8_t *)buf;
    while (count > 0) {
        uint32_t chunk = count > AHCI_CHUNK_SECTORS
                       ? AHCI_CHUNK_SECTORS : count;
        uint32_t bytes = chunk * BLOCK_SECTOR_SIZE;
        if (is_write)
            copy_to_bounce(dev, p, bytes);
        uint8_t fis[AHCI_FIS_H2D_BYTES];
        ahci_fis_rw(fis, is_write, lba, chunk);
        int rc = ahci_submit(dev, fis, is_write, bytes);
        if (rc != BLOCK_OK)
            return rc; /* earlier chunks already transferred */
        if (!is_write)
            copy_from_bounce(dev, p, bytes);
        p += bytes;
        lba += chunk;
        count -= chunk;
    }
    return BLOCK_OK;
}

static int ahci_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    return ahci_rw(ctx, lba, count, buf, 0);
}

static int ahci_write(void *ctx, uint64_t lba, uint32_t count,
                      const void *buf)
{
    return ahci_rw(ctx, lba, count, (void *)buf, 1);
}

static int ahci_flush(void *ctx)
{
    ahci_state_t *dev = ctx;
    if (!dev || !dev->present)
        return BLOCK_ERR_INVAL;
    uint8_t fis[AHCI_FIS_H2D_BYTES];
    ahci_fis_h2d(fis, (uint8_t)AHCI_ATA_FLUSH_CACHE_EXT, 0, 0, 0);
    return ahci_submit(dev, fis, 0, 0);
}

static void fill_blockdev(ahci_state_t *dev, blockdev_t *out)
{
    out->ctx = dev;
    out->sector_count = dev->sectors;
    out->read = ahci_read;
    out->write = ahci_write;
    out->flush = ahci_flush;
}

int ahci_present(void)
{
    return g_dev_count > 0;
}

const char *ahci_model(void)
{
    return g_dev_count > 0 ? g_devs[0].model : "";
}

uint64_t ahci_sectors(void)
{
    return g_dev_count > 0 ? g_devs[0].sectors : 0;
}

int ahci_device_count(void)
{
    return g_dev_count;
}

const char *ahci_model_nth(int nth)
{
    return (nth >= 0 && nth < g_dev_count) ? g_devs[nth].model : "";
}

uint64_t ahci_sectors_nth(int nth)
{
    return (nth >= 0 && nth < g_dev_count) ? g_devs[nth].sectors : 0;
}

/* Probe one AHCI controller: map the ABAR, enable AHCI mode, look
 * for the first port with a SATA disk. On success dev->abar/port
 * are set and 0 is returned (engine not yet started, DMA not yet
 * allocated). On failure a BLOCK_ERR_* is returned and the caller
 * may try the next controller; the ABAR mapping is leaked (there is
 * no unmap API), bounded at one mapping per controller probed. */
static int probe_controller(const pci_device_t *pci,
                            ahci_state_t *dev)
{
    pci_bar_t bar5;
    /* ABAR is a 32-bit memory BAR (AHCI spec 2.1.11); a 64-bit BAR5
     * would put its high dword over the CardBus CIS pointer, which
     * pci_device_t does not carry, so reject it rather than guess. */
    if (pci_bar_decode(pci->bar[5], 0, &bar5) != 0 || bar5.is_io
        || bar5.is_64 || bar5.addr == 0)
        return BLOCK_ERR_UNSUPP;

    pci_enable_bus_master(pci); /* MEM space + bus mastering + no INTx */
    volatile uint8_t *abar =
        (volatile uint8_t *)kernel_mmio_map(bar5.addr, AHCI_ABAR_MAP_BYTES);
    if (abar == 0)
        return BLOCK_ERR_NOMEM;

    uint32_t cap = rd32(abar, HBA_CAP);
    if (cap == 0xFFFFFFFFu)
        return BLOCK_ERR_IO; /* MMIO not responding */
    uint32_t nports = (cap & CAP_NP_MASK) + 1u;
    if (nports > 32u)
        nports = 32u;

    /* Enable AHCI mode before touching port registers (the HBA may
     * still be in legacy IDE emulation), interrupts off: polling. */
    if (wait_reg(abar, HBA_GHC, GHC_HR, 0, AHCI_POLL_LIMIT) != 0)
        return BLOCK_ERR_TIMEOUT; /* reset never finished */
    uint32_t ghc = rd32(abar, HBA_GHC);
    wr32(abar, HBA_GHC, (ghc | GHC_AE) & ~GHC_IE);
    if ((rd32(abar, HBA_GHC) & GHC_AE) == 0)
        return BLOCK_ERR_UNSUPP; /* AE did not stick */

    uint32_t pi = rd32(abar, HBA_PI);
    for (uint32_t port_no = 0; port_no < nports; port_no++) {
        if ((pi & (1u << port_no)) == 0)
            continue;
        volatile uint8_t *port = abar + 0x100u + port_no * 0x80u;
        if ((rd32(port, PX_SSTS) & PX_SSTS_DET_MASK) != PX_SSTS_DET_OK)
            continue; /* nothing attached / link down */
        uint32_t sig = rd32(port, PX_SIG);
        for (uint32_t spins = 0;
             sig == 0xFFFFFFFFu && spins < AHCI_SIG_POLL_LIMIT; spins++) {
            hal_pause();
            if ((rd32(port, PX_SSTS) & PX_SSTS_DET_MASK)
                != PX_SSTS_DET_OK)
                break;
            sig = rd32(port, PX_SIG);
        }
        /* Skip ports already claimed by an earlier candidate. */
        int claimed = 0;
        for (int c = 0; c < g_claimed_count; c++)
            if (g_claimed[c].abar_pa == bar5.addr &&
                g_claimed[c].port_no == port_no)
                claimed = 1;
        if (claimed)
            continue;
        if (sig != AHCI_SIG_SATA_DISK) {
            klog(LOG_INFO, "ahci",
                 "port %u signature %x is not a SATA disk, skipping",
                 (uint64_t)port_no, (uint64_t)sig);
            continue;
        }
        if (g_claimed_count < 8) {
            g_claimed[g_claimed_count].abar_pa = bar5.addr;
            g_claimed[g_claimed_count].port_no = port_no;
            g_claimed_count++;
        }
        dev->abar_pa = bar5.addr;
        dev->abar = abar;
        dev->port = port;
        dev->port_no = port_no;
        return BLOCK_OK;
    }
    return BLOCK_ERR_NODEV; /* controller present, no SATA disk */
}

int ahci_init_candidate(int nth, blockdev_t *out)
{
    if (out == 0 || nth < 0 || nth >= AHCI_MAX_DEVS)
        return BLOCK_ERR_INVAL;
    if (nth < g_dev_count) {
        fill_blockdev(&g_devs[nth], out);
        return BLOCK_OK;
    }
    if (nth > g_dev_count)
        return BLOCK_ERR_NODEV; /* probe in order */
    ahci_state_t *dev = &g_devs[g_dev_count];
    if (dev->broken)
        return BLOCK_ERR_IO; /* poisoned: DMA may still be live */
    dev->broken = 0;
    dev->sectors = 0;
    dev->model[0] = '\0';

    static pci_device_t devs[32]; /* static: not re-entrant anyway */
    int n = pci_scan(devs, 32);
    if (n < 0)
        return BLOCK_ERR_IO;

    int rc = BLOCK_ERR_NODEV;
    int found = 0;
    for (int i = 0; i < n && !found; i++) {
        if (devs[i].class_code != AHCI_PCI_CLASS
            || devs[i].subclass != AHCI_PCI_SUBCLASS
            || devs[i].prog_if != AHCI_PCI_PROG_IF)
            continue;
        rc = probe_controller(&devs[i], dev);
        if (rc == BLOCK_OK)
            found = 1;
        /* else: no usable disk on this controller, try the next */
    }
    if (!found) {
        klog(LOG_INFO, "ahci", "no AHCI SATA disk found (rc=%d)",
             (int64_t)rc);
        return rc;
    }

    /* DMA memory: allocated once and reused across init retries, so
     * a failed attempt leaks nothing and a late DMA after an
     * IDENTIFY timeout lands in memory we still own. */
    if (dev->dma_pa == 0) {
        uint64_t pa = frames_alloc_contiguous(DMA_PAGES);
        if (pa == 0 || (pa & (DMA_PAGE_SIZE - 1u)) != 0)
            return BLOCK_ERR_NOMEM;
        void *va = phys_ptr(pa);
        if (va == 0)
            return BLOCK_ERR_NOMEM; /* frames leak: no safe free here */
        dev->dma_pa = pa;
        dev->dma = (uint8_t *)va;
    }
    uint32_t cap = rd32(dev->abar, HBA_CAP);
    if ((cap & CAP_S64A) == 0
        && dev->dma_pa + (uint64_t)DMA_PAGES * DMA_PAGE_SIZE
               > 0x100000000ull)
        return BLOCK_ERR_NOMEM; /* HBA cannot address our DMA memory */
    zero_dma(dev, 0, DMA_PAGES * DMA_PAGE_SIZE);

    volatile uint8_t *port = dev->port;
    /* Firmware may have left the engine running on its own command
     * list; stop both engines before reprogramming the bases. */
    if (stop_cmd_engine(port) != 0 || stop_fis_receive(port) != 0)
        return BLOCK_ERR_TIMEOUT;
    if (rd32(port, PX_CI) != 0 || rd32(port, PX_SACT) != 0)
        return BLOCK_ERR_IO; /* stale issued commands we cannot clear */

    uint64_t clb_pa = dev->dma_pa + DMA_CLB_OFF;
    uint64_t fb_pa = dev->dma_pa + DMA_FB_OFF;
    wr32(port, PX_CLB, (uint32_t)(clb_pa & 0xFFFFFFFFu));
    wr32(port, PX_CLBU, (uint32_t)(clb_pa >> 32));
    wr32(port, PX_FB, (uint32_t)(fb_pa & 0xFFFFFFFFu));
    wr32(port, PX_FBU, (uint32_t)(fb_pa >> 32));
    wr32(port, PX_IE, 0); /* polling: no port interrupts */
    clear_port_errors(dev->abar, port, dev->port_no);
    uint32_t cmd = rd32(port, PX_CMD);
    cmd = (cmd & ~PX_CMD_ATAPI) | PX_CMD_SUD | PX_CMD_POD;
    wr32(port, PX_CMD, cmd);

    if (start_port(dev->abar, port, dev->port_no) != 0)
        return BLOCK_ERR_TIMEOUT;

    uint8_t fis[AHCI_FIS_H2D_BYTES];
    ahci_fis_h2d(fis, (uint8_t)AHCI_ATA_IDENTIFY, 0, 0, 0);
    rc = ahci_submit(dev, fis, 0, BLOCK_SECTOR_SIZE);
    if (rc != BLOCK_OK) {
        klog(LOG_ERROR, "ahci", "IDENTIFY DEVICE failed (rc=%d)",
             (int64_t)rc);
        return rc; /* engine state: stopped by recovery or poisoned */
    }

    uint16_t id[256];
    const volatile uint8_t *bounce = dev->dma + DMA_BOUNCE_OFF;
    for (uint32_t i = 0; i < 256u; i++)
        id[i] = (uint16_t)(bounce[2u * i]
                           | ((uint16_t)bounce[2u * i + 1u] << 8));

    uint32_t logical = ahci_identify_logical_sector_size(id);
    if (logical != BLOCK_SECTOR_SIZE) {
        klog(LOG_ERROR, "ahci",
             "logical sector size %u not supported (need 512)",
             (uint64_t)logical);
        (void)stop_cmd_engine(port);
        return BLOCK_ERR_UNSUPP;
    }
    uint64_t sectors = ahci_identify_sectors(id);
    if (sectors == 0) {
        klog(LOG_ERROR, "ahci", "IDENTIFY reports zero capacity");
        (void)stop_cmd_engine(port);
        return BLOCK_ERR_NODEV;
    }

    dev->sectors = sectors;
    ahci_identify_model(id, dev->model);
    dev->present = 1;
    g_dev_count++;
    fill_blockdev(dev, out);
    klog(LOG_INFO, "ahci",
         "port %u model '%s' sectors=%u (%u MiB) version=%x",
         (uint64_t)dev->port_no, dev->model, sectors,
         sectors / 2048u, (uint64_t)rd32(dev->abar, HBA_VS));
    return BLOCK_OK;
}

int ahci_init(blockdev_t *out)
{
    return ahci_init_candidate(0, out);
}
