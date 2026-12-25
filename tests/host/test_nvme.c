/* Host tests for drivers/nvme.h pure helpers + nvme_init
 * rejection paths (PCI/kernel services are test doubles; the real
 * device path is exercised in QEMU with -device nvme). */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "nvme.h"
#include "log.h"

static int passed, failed;
#define CHECK(name, cond) do { \
    if (cond) { passed++; printf("PASS %s\n", name); } \
    else { failed++; printf("FAIL %s (line %d)\n", name, __LINE__); } \
} while (0)

/* --- test doubles --- */
static pci_device_t fake_devs[4];
static int fake_ndevs;
int pci_scan(pci_device_t *out, int max)
{
    int n = fake_ndevs < max ? fake_ndevs : max;
    memcpy(out, fake_devs, (size_t)n * sizeof(*out));
    return n;
}
int pci_bar_decode(uint32_t bar_lo, uint32_t bar_hi, pci_bar_t *out)
{
    if (!out || bar_lo == 0)
        return -1;
    memset(out, 0, sizeof(*out));
    if (bar_lo & 1u) {
        out->is_io = 1;
        out->addr = bar_lo & ~3u;
        return 0;
    }
    out->is_64 = ((bar_lo >> 1) & 3u) == 2u;
    out->addr = bar_lo & ~0xFu;
    if (out->is_64)
        out->addr |= (uint64_t)bar_hi << 32;
    return 0;
}
void pci_enable_bus_master(const pci_device_t *dev) { (void)dev; }
uint64_t frames_alloc_contiguous(uint32_t n) { (void)n; return 0; }
void *phys_ptr(uint64_t pa) { (void)pa; return NULL; }
void *kernel_mmio_map(uint64_t pa, uint64_t size)
{
    (void)pa; (void)size;
    return NULL;
}
/* log.h klog is used by nvme.c */
void klog(enum log_level level, const char *tag, const char *fmt, ...)
{
    (void)level; (void)tag; (void)fmt;
}

int main(void)
{
    nvme_sqe_t e;
    nvme_sqe_rw(&e, 0, 7, 1, 0x123456789ULL, 16,
                0x100000ULL, 0x101000ULL);
    CHECK("sqe read opcode/cid",
          e.dw[0] == (NVME_IO_READ | (7u << 16)) && e.dw[1] == 1);
    CHECK("sqe prp", e.dw[6] == 0x100000u && e.dw[8] == 0x101000u);
    CHECK("sqe lba/nlb", e.dw[10] == 0x23456789u && e.dw[11] == 0x1u &&
          e.dw[12] == 15u);
    nvme_sqe_rw(&e, 1, 1, 1, 0, 1, 0x2000ULL, 0);
    CHECK("sqe write single", (e.dw[0] & 0xFFu) == NVME_IO_WRITE &&
          e.dw[12] == 0 && e.dw[8] == 0);

    nvme_cqe_t c;
    memset(&c, 0, sizeof(c));
    c.dw[3] = (1u << 16); /* phase 1, status 0 */
    CHECK("cqe ok", nvme_cqe_phase(&c) == 1 && nvme_cqe_status(&c) == 0);
    c.dw[3] = (0x123u << 17);
    CHECK("cqe error status", nvme_cqe_phase(&c) == 0 &&
          nvme_cqe_status(&c) == 0x123u);

    static uint8_t id[4096];
    memset(id, 0, sizeof(id));
    uint64_t nsze = 131072;
    memcpy(id, &nsze, 8);
    id[26] = 0; /* FLBAS format 0 */
    id[128 + 2] = 9; /* LBADS=9 -> 512 */
    CHECK("identify nsze", nvme_identify_nsze(id) == 131072);
    CHECK("identify lba 512", nvme_identify_lba_size(id) == 512);
    id[128 + 2] = 12;
    CHECK("identify lba 4096", nvme_identify_lba_size(id) == 4096);
    id[128 + 2] = 3;
    CHECK("identify lba bogus rejected",
          nvme_identify_lba_size(id) == 0);

    memset(id, ' ', sizeof(id));
    memcpy(id + 24, "QEMU NVMe Ctrl", 14);
    char model[NVME_MODEL_MAX + 1];
    nvme_identify_model(id, model);
    CHECK("identify model trimmed",
          strcmp(model, "QEMU NVMe Ctrl") == 0);

    blockdev_t dev;
    fake_ndevs = 0;
    CHECK("init no device", nvme_init(&dev) == BLOCK_ERR_NODEV);
    CHECK("init null out", nvme_init(NULL) == BLOCK_ERR_INVAL);
    memset(fake_devs, 0, sizeof(fake_devs));
    fake_devs[0].class_code = 0x01;
    fake_devs[0].subclass = 0x08;
    fake_devs[0].prog_if = 0x02;
    fake_devs[0].bar[0] = 0xC001u; /* I/O BAR: unsupported */
    fake_ndevs = 1;
    CHECK("init io bar rejected", nvme_init(&dev) == BLOCK_ERR_UNSUPP);
    CHECK("not present after failures", nvme_present() == 0);

    /* review: doorbell stride/MMIO size + MDTS clamp */
    CHECK("doorbell dstrd0", nvme_doorbell_offset(4, 1, 1) == 0x100Cu);
    CHECK("doorbell dstrd4 io cq",
          nvme_doorbell_offset(64, 1, 1) == 0x1000u + 192u);
    CHECK("mmio size dstrd15 covers doorbells",
          nvme_mmio_size(4u << 15) == 0x1000u + 3u * 131072u + 4u);
    CHECK("mdts 0 unlimited", nvme_mdts_chunk_sectors(0) == 16);
    CHECK("mdts 1 = 8KiB", nvme_mdts_chunk_sectors(1) == 16);
    CHECK("mdts large capped", nvme_mdts_chunk_sectors(9) == 16);
    /* 2^0*4KiB would be 8 sectors but MDTS=0 means unlimited;
     * sub-sector limits cannot be expressed with 4KiB pages. */

    printf("NVME-TESTS PASS=%d FAIL=%d SKIP=0\n", passed, failed);
    return failed ? 1 : 0;
}
