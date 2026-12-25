/* NVMe block driver (M11 fase 4): polling, one controller,
 * namespace 1, admin + one I/O queue pair.
 *
 * Scope, declared: PCI class 01/08/02, BAR0 MMIO, 4 KiB pages
 * (CAP.MPSMIN must allow it), 512-byte LBA format only, transfers
 * chunked to 8 KiB through a DMA bounce buffer (PRP1+PRP2, no PRP
 * lists), no interrupts (IEN=0, INTx disabled), no SGL, no
 * multiple namespaces/queues, no APST/power management. A timeout
 * poisons the device (late DMA could corrupt the bounce buffer),
 * same policy as AHCI. Calls must be serialised by the caller.
 * Root-from-NVMe goes through the normal VFS registry/GPT path;
 * blank auto-format stays virtio-only, an NVMe disk is never
 * auto-formatted. */
#ifndef TUSHI_DRIVERS_NVME_H
#define TUSHI_DRIVERS_NVME_H

#include <stdint.h>
#include <stddef.h>
#include "block.h"
#include "pci.h"

#define NVME_PCI_CLASS    0x01u
#define NVME_PCI_SUBCLASS 0x08u /* NVM */
#define NVME_PCI_PROG_IF  0x02u /* NVMe */

/* Admin opcodes / I/O opcodes used. */
#define NVME_ADMIN_DELETE_SQ 0x00u
#define NVME_ADMIN_CREATE_SQ 0x01u
#define NVME_ADMIN_DELETE_CQ 0x04u
#define NVME_ADMIN_CREATE_CQ 0x05u
#define NVME_ADMIN_IDENTIFY  0x06u
#define NVME_IO_FLUSH        0x00u
#define NVME_IO_WRITE        0x01u
#define NVME_IO_READ         0x02u

#define NVME_QUEUE_DEPTH 64u
#define NVME_CHUNK_SECTORS 16u /* 8 KiB: PRP1 + PRP2, no PRP list */
#define NVME_MODEL_MAX 40u

/* Submission queue entry: 64 bytes, 16 dwords (NVMe spec 4.2). */
typedef struct {
    uint32_t dw[16];
} nvme_sqe_t;
/* Completion queue entry: 16 bytes. dw3: CID[15:0], phase[16],
 * status field[31:17] (SCT/SC). */
typedef struct {
    uint32_t dw[4];
} nvme_cqe_t;

_Static_assert(sizeof(nvme_sqe_t) == 64, "SQE must be 64 bytes");
_Static_assert(sizeof(nvme_cqe_t) == 16, "CQE must be 16 bytes");

/* --- Pure helpers (host-testable) --- */

/* Encode an I/O read/write SQE: opcode, CID, NSID, PRP1/PRP2,
 * starting LBA (dw10/11), NLB = sectors-1 (dw12[15:0]). */
static inline void nvme_sqe_rw(nvme_sqe_t *e, int is_write,
                               uint16_t cid, uint32_t nsid,
                               uint64_t lba, uint32_t sectors,
                               uint64_t prp1, uint64_t prp2)
{
    for (int i = 0; i < 16; i++)
        e->dw[i] = 0;
    e->dw[0] = (is_write ? NVME_IO_WRITE : NVME_IO_READ) |
               ((uint32_t)cid << 16);
    e->dw[1] = nsid;
    e->dw[6] = (uint32_t)prp1;
    e->dw[7] = (uint32_t)(prp1 >> 32);
    e->dw[8] = (uint32_t)prp2;
    e->dw[9] = (uint32_t)(prp2 >> 32);
    e->dw[10] = (uint32_t)lba;
    e->dw[11] = (uint32_t)(lba >> 32);
    e->dw[12] = (sectors - 1u) & 0xFFFFu;
}

/* Completion status: 0 = success. Phase is separate. */
static inline uint32_t nvme_cqe_status(const nvme_cqe_t *e)
{
    return (e->dw[3] >> 17) & 0x7FFu;
}
static inline int nvme_cqe_phase(const nvme_cqe_t *e)
{
    return (int)((e->dw[3] >> 16) & 1u);
}

/* Namespace size in LBAs from Identify Namespace data (NSZE at
 * bytes 0..7) and LBA format size: FLBAS byte 26 selects the
 * format, LBAF entries at byte 128, LBADS at bits 16..23 of each
 * 4-byte entry (size = 2^LBADS). Returns 0 size on bad data. */
static inline uint64_t nvme_identify_nsze(const uint8_t id[4096])
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--)
        v = (v << 8) | id[i];
    return v;
}
static inline uint32_t nvme_identify_lba_size(const uint8_t id[4096])
{
    uint32_t flbas = id[26] & 0xFu;
    const uint8_t *lbaf = id + 128 + flbas * 4;
    uint32_t lbads = lbaf[2];
    if (lbads < 9 || lbads > 16)
        return 0;
    return 1u << lbads;
}

/* Model string from Identify Controller data (bytes 24..63,
 * space-padded ASCII, not NUL-terminated). */
static inline void nvme_identify_model(const uint8_t id[4096],
                                       char out[NVME_MODEL_MAX + 1])
{
    uint32_t lo = 0, hi = NVME_MODEL_MAX;
    while (lo < hi && (id[24 + lo] == ' ' || id[24 + lo] == 0))
        lo++;
    while (hi > lo && (id[24 + hi - 1] == ' ' || id[24 + hi - 1] == 0))
        hi--;
    uint32_t n = 0;
    for (uint32_t i = lo; i < hi; i++) {
        uint8_t c = id[24 + i];
        out[n++] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
    }
    out[n] = '\0';
}

/* Doorbell register offset: 0x1000 + (2*qid + cq) * stride,
 * stride = 4 << CAP.DSTRD. Review: with DSTRD > 0 the I/O queue
 * doorbells sit beyond an 8 KiB MMIO window. */
static inline uint32_t nvme_doorbell_offset(uint32_t stride,
                                            uint32_t qid, int cq)
{
    return 0x1000u + (2u * qid + (cq ? 1u : 0u)) * stride;
}
static inline uint64_t nvme_mmio_size(uint32_t stride)
{
    return (uint64_t)nvme_doorbell_offset(stride, 1, 1) + 4u;
}
/* Max sectors per command from Identify Controller MDTS (byte
 * 77): max transfer = 2^MDTS * minimum page size (4 KiB here,
 * MPSMIN==0 enforced); MDTS=0 means no limit. Capped by the
 * 8 KiB bounce buffer. Returns 0 when even one sector exceeds
 * the controller limit. */
static inline uint32_t nvme_mdts_chunk_sectors(uint8_t mdts)
{
    if (mdts == 0)
        return NVME_CHUNK_SECTORS;
    if (mdts >= 16)
        return NVME_CHUNK_SECTORS;
    uint64_t max_bytes = 4096ULL << mdts;
    uint64_t sectors = max_bytes / 512u;
    if (sectors == 0)
        return 0;
    return sectors > NVME_CHUNK_SECTORS ? NVME_CHUNK_SECTORS
                                        : (uint32_t)sectors;
}

/* --- Driver API (singleton, like AHCI) --- */
int nvme_init(blockdev_t *out);
int nvme_present(void);
const char *nvme_model(void);
uint64_t nvme_sectors(void);

#endif
