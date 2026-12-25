/* AHCI (SATA) block device driver, polling, one disk (M9).
 *
 * Target: QEMU q35 `-device ahci,id=ahci0 -device ide-hd,drive=hd0,
 * bus=ahci0.0`, i.e. a PCI mass-storage/SATA/AHCI controller (class
 * 0x01, subclass 0x06, prog-if 0x01) whose BAR5 (ABAR) is the HBA
 * MMIO register block, with a SATA disk (port signature 0x00000101)
 * on one of its ports. The first such disk found is used; ATAPI,
 * port multipliers, SEMB, NCQ, hot-plug and further controllers /
 * disks are NOT supported.
 *
 * Design choices (deliberately small, same shape as virtio_blk):
 *  - Singleton: ahci_init() fills a blockdev_t whose ctx is driver
 *    private static state. One command slot (slot 0), one request in
 *    flight, completion by bounded POLLING of PxCI. PxIE and GHC.IE
 *    stay 0 and pci_enable_bus_master() sets PCI INTx-disable, so no
 *    interrupt line is ever asserted. Calls must be serialised by
 *    the caller and must not be made from interrupt context.
 *  - Data always goes through a private 64 KiB DMA bounce buffer, so
 *    transfers are split into chunks of at most 128 sectors and
 *    caller buffers need no physical contiguity or alignment. Each
 *    chunk is one READ/WRITE DMA EXT (LBA48) command with a single
 *    PRDT entry. FLUSH CACHE EXT backs dev.flush.
 *  - Only 512-byte logical sectors are accepted (IDENTIFY word 106 /
 *    117-118); a 4Kn disk is rejected with BLOCK_ERR_UNSUPP rather
 *    than silently mis-addressed.
 *  - A completion timeout poisons the device: later calls fail with
 *    BLOCK_ERR_IO, because a late DMA completion could otherwise
 *    corrupt the next request reusing slot 0 / the bounce buffer.
 *    A device-reported error (PxIS.TFES / PxTFD.ERR) instead triggers
 *    one bounded port-recovery attempt (stop engine, COMRESET,
 *    restart); if that fails the device is poisoned the same way.
 *    No path hangs forever and nothing panics.
 *
 * Kernel services used by ahci.c (declared extern there, following
 * virtio_blk.h's convention of not including kernel.h from drivers/):
 * frames_alloc_contiguous(), phys_ptr(), kernel_mmio_map() (UC/NX
 * MMIO mapping of the ABAR) and klog(). */
#ifndef TUSHI_DRIVERS_AHCI_H
#define TUSHI_DRIVERS_AHCI_H

#include <stdint.h>
#include <stddef.h>
#include "block.h"
#include "pci.h"

#define AHCI_PCI_CLASS     0x01u /* mass storage */
#define AHCI_PCI_SUBCLASS  0x06u /* SATA */
#define AHCI_PCI_PROG_IF   0x01u /* AHCI 1.0 */

#define AHCI_SIG_SATA_DISK 0x00000101u /* PxSIG: SATA disk */
#define AHCI_SIG_ATAPI     0xEB140101u /* not supported */
#define AHCI_SIG_SEMB      0xC33C0101u /* not supported */
#define AHCI_SIG_PM        0x96690101u /* not supported */

#define AHCI_BOUNCE_BYTES   65536u
#define AHCI_CHUNK_SECTORS  (AHCI_BOUNCE_BYTES / BLOCK_SECTOR_SIZE) /* 128 */
#define AHCI_MODEL_MAX      40u /* IDENTIFY words 27..46 = 40 chars */

/* ATA commands used (ACS). */
#define AHCI_ATA_READ_DMA_EXT    0x25u
#define AHCI_ATA_WRITE_DMA_EXT   0x35u
#define AHCI_ATA_FLUSH_CACHE_EXT 0xEAu
#define AHCI_ATA_IDENTIFY        0xECu

/* Register H2D FIS is 20 bytes = 5 dwords (AHCI spec 4.2.1). */
#define AHCI_FIS_H2D_BYTES 20u
#define AHCI_FIS_H2D_DWORDS 5u

/* Command header (AHCI spec 4.2.2), device-visible layout, 32 bytes.
 * dw0: CFL[4:0] A[5] W[6] P[7] R[8] B[9] C[10] rsvd[11] PMP[15:12]
 *      PRDTL[31:16]. dw1 = PRDBC (bytes transferred, written by HBA).
 * dw2/dw3 = command table base address (128-byte aligned). */
typedef struct {
    uint32_t dw0;
    uint32_t prdbc;
    uint32_t ctba;
    uint32_t ctbau;
    uint32_t reserved[4];
} ahci_cmd_header_t;

/* Physical Region Descriptor Table entry (AHCI spec 4.2.3.3),
 * 16 bytes. dbc: I[31] (interrupt on completion), DBC[21:0] =
 * byte count - 1; the byte count must be even and at most 4 MiB,
 * and dba must be word (2-byte) aligned. */
typedef struct {
    uint32_t dba;
    uint32_t dbau;
    uint32_t reserved;
    uint32_t dbc;
} ahci_prdt_entry_t;

/* Command table (AHCI spec 4.2.3): CFIS 64 bytes (only the first
 * 20 used by a Register H2D FIS), ACMD 16 (ATAPI only, unused),
 * reserved 48, then PRDT entries. 128-byte aligned. */
typedef struct {
    uint8_t cfis[64];
    uint8_t acmd[16];
    uint8_t reserved[48];
    ahci_prdt_entry_t prdt[]; /* PRDTL entries follow */
} ahci_cmd_table_t;

_Static_assert(sizeof(ahci_cmd_header_t) == 32, "cmd header must be 32");
_Static_assert(sizeof(ahci_prdt_entry_t) == 16, "PRDT entry must be 16");
_Static_assert(sizeof(ahci_cmd_table_t) == 128, "cmd table hdr must be 128");
_Static_assert(offsetof(ahci_cmd_table_t, prdt) == 128, "PRDT at +128");

/* --- Pure helpers (host-testable, no hardware access) --- */

/* Encode a Register Host-to-Device FIS (type 0x27, C=1: this FIS
 * carries a command) into fis[20], zeroing the rest. `device` is the
 * ATA Device register (0x40 = LBA mode for the DMA EXT commands, 0
 * for IDENTIFY/FLUSH). `lba` is truncated to 48 bits. `count` is the
 * 16-bit sector count; per ATA a count of 0 (or 65536, which encodes
 * to 0) means 65536 sectors for the EXT commands. Features, ICC and
 * Control are 0. */
static inline void ahci_fis_h2d(uint8_t fis[AHCI_FIS_H2D_BYTES],
                                uint8_t command, uint8_t device,
                                uint64_t lba, uint32_t count)
{
    for (uint32_t i = 0; i < AHCI_FIS_H2D_BYTES; i++)
        fis[i] = 0;
    fis[0] = 0x27u;          /* FIS type: Register H2D */
    fis[1] = 0x80u;          /* C=1, PMP=0 */
    fis[2] = command;
    fis[3] = 0;              /* Features (low) */
    fis[4] = (uint8_t)(lba & 0xFFu);
    fis[5] = (uint8_t)((lba >> 8) & 0xFFu);
    fis[6] = (uint8_t)((lba >> 16) & 0xFFu);
    fis[7] = device;
    fis[8] = (uint8_t)((lba >> 24) & 0xFFu);
    fis[9] = (uint8_t)((lba >> 32) & 0xFFu);
    fis[10] = (uint8_t)((lba >> 40) & 0xFFu);
    fis[11] = 0;             /* Features (high) */
    fis[12] = (uint8_t)(count & 0xFFu);
    fis[13] = (uint8_t)((count >> 8) & 0xFFu);
    /* fis[14] ICC, fis[15] Control, fis[16..19] reserved: 0 */
}

/* Encode a READ DMA EXT (is_write == 0) or WRITE DMA EXT FIS. */
static inline void ahci_fis_rw(uint8_t fis[AHCI_FIS_H2D_BYTES],
                               int is_write, uint64_t lba, uint32_t count)
{
    ahci_fis_h2d(fis,
                 is_write ? (uint8_t)AHCI_ATA_WRITE_DMA_EXT
                          : (uint8_t)AHCI_ATA_READ_DMA_EXT,
                 0x40u /* LBA mode */, lba, count);
}

/* Command-header DW0: CFL in dwords, W = host-to-device data,
 * PRDTL entries. A/P/R/B/C/PMP are all 0 (no ATAPI, no prefetch,
 * no reset/BIST/clear-busy, no port multiplier). */
static inline uint32_t ahci_cmd_header_dw0(uint32_t cfl_dwords,
                                           int is_write, uint32_t prdtl)
{
    return (cfl_dwords & 0x1Fu)
         | (is_write ? (1u << 6) : 0u)
         | ((prdtl & 0xFFFFu) << 16);
}

/* Encode one PRDT entry for `bytes` at physical address `pa`, with
 * the interrupt-on-completion bit clear (polling driver). Returns 0,
 * or -1 if the transfer cannot be described by one entry: bytes == 0,
 * bytes > 4 MiB, odd byte count, or odd `pa` (AHCI spec 4.2.3.3).
 * On failure *e is left untouched; e must not be NULL. */
static inline int ahci_prdt_encode(ahci_prdt_entry_t *e, uint64_t pa,
                                   uint32_t bytes)
{
    if (e == 0 || bytes == 0 || bytes > 0x400000u || (bytes & 1u) != 0
        || (pa & 1u) != 0)
        return -1;
    e->dba = (uint32_t)(pa & 0xFFFFFFFFu);
    e->dbau = (uint32_t)(pa >> 32);
    e->reserved = 0;
    e->dbc = bytes - 1u; /* I=0 */
    return 0;
}

/* Sector count from IDENTIFY DEVICE data (256 words): the 48-bit
 * count in words 100..103 when word 83 says LBA48 is supported
 * (validity bits 15:14 == 01b and bit 10 set) and the count is
 * non-zero, else the 28-bit count in words 60..61. 0 = no capacity
 * reported. */
static inline uint64_t ahci_identify_sectors(const uint16_t id[256])
{
    uint64_t lba48 = (uint64_t)id[100]
                   | ((uint64_t)id[101] << 16)
                   | ((uint64_t)id[102] << 32)
                   | ((uint64_t)id[103] << 48);
    if ((id[83] & 0xC000u) == 0x4000u && (id[83] & (1u << 10)) != 0
        && lba48 != 0)
        return lba48;
    return (uint64_t)id[60] | ((uint64_t)id[61] << 16);
}

/* Logical sector size in bytes from IDENTIFY data: 512 unless word
 * 106 is valid (bits 15:14 == 01b) and its bit 12 says the logical
 * sector is longer than 256 words, in which case words 117..118
 * hold the size in words. A reported size of 0 words falls back
 * to 512. */
static inline uint32_t ahci_identify_logical_sector_size(
    const uint16_t id[256])
{
    if ((id[106] & 0xC000u) == 0x4000u && (id[106] & (1u << 12)) != 0) {
        uint32_t words = (uint32_t)id[117] | ((uint32_t)id[118] << 16);
        if (words != 0)
            return words * 2u;
    }
    return BLOCK_SECTOR_SIZE;
}

/* Model string from IDENTIFY words 27..46: each word holds two
 * ASCII chars, first char in the high byte. Leading/trailing spaces
 * and NULs are trimmed, non-printable bytes become '?', and the
 * result is always NUL-terminated in out[AHCI_MODEL_MAX + 1]. */
static inline void ahci_identify_model(const uint16_t id[256],
                                       char out[AHCI_MODEL_MAX + 1])
{
    char raw[AHCI_MODEL_MAX];
    for (uint32_t i = 0; i < AHCI_MODEL_MAX / 2u; i++) {
        raw[2u * i] = (char)(id[27u + i] >> 8);
        raw[2u * i + 1u] = (char)(id[27u + i] & 0xFFu);
    }
    uint32_t lo = 0, hi = AHCI_MODEL_MAX;
    while (lo < hi && (raw[lo] == ' ' || raw[lo] == '\0'))
        lo++;
    while (hi > lo && (raw[hi - 1u] == ' ' || raw[hi - 1u] == '\0'))
        hi--;
    uint32_t n = 0;
    for (uint32_t i = lo; i < hi; i++) {
        char c = raw[i];
        out[n++] = (c >= 0x20 && c < 0x7F) ? c : '?';
    }
    out[n] = '\0';
}

/* --- Driver API --- */

/* Find the first AHCI controller with a SATA disk, initialise it
 * (GHC.AE, port engine, IDENTIFY DEVICE) and fill *out as a ready
 * blockdev (read/write/flush, sector_count). Returns 0 or a negative
 * BLOCK_ERR_*: INVAL (out NULL), NODEV (no AHCI controller, or no
 * SATA disk on any of its ports), UNSUPP (BAR5 not a usable 32-bit
 * MMIO BAR, or non-512-byte logical sectors), NOMEM (ABAR mapping
 * or DMA allocation failed), TIMEOUT / IO (device wedged or errored
 * during IDENTIFY).
 *
 * Singleton and not re-entrant: after a successful init, calling it
 * again just refills *out with the same device and returns 0. After
 * a failed init it may be retried (DMA frames from the failed
 * attempt are freed; the ABAR mapping, which has no unmap API, is
 * leaked, bounded at one mapping per attempt). */
int ahci_init(blockdev_t *out);

/* 1 after a successful ahci_init(), else 0. Stays 1 even if the
 * device later breaks (calls then fail with BLOCK_ERR_IO). */
int ahci_present(void);
/* Multi-device (M9 integration): candidates are probed in PCI/port
 * order; candidate 0 may be the boot ESP disk on q35, so callers
 * that write must check content before treating a disk as scratch.
 * Probe in order (nth == device count probes the next one). */
int ahci_init_candidate(int nth, blockdev_t *out);
int ahci_device_count(void);
const char *ahci_model_nth(int nth);
uint64_t ahci_sectors_nth(int nth);

/* IDENTIFY model string, "" before a successful init. Points to
 * driver-static storage; never NULL. */
const char *ahci_model(void);

/* Disk capacity in 512-byte sectors, 0 before a successful init. */
uint64_t ahci_sectors(void);

#endif /* TUSHI_DRIVERS_AHCI_H */
