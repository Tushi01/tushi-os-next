/* Host unit tests for the pure parts of drivers/ahci.h (FIS/PRDT/
 * command-header encoding, IDENTIFY parsing, device-visible struct
 * layouts) plus ahci_init rejection paths that must not touch
 * hardware. PCI and the kernel services ahci.c binds to are test
 * doubles below, so do NOT link drivers/pci.c here (duplicate
 * symbols); the real device path is only exercised by booting QEMU
 * with `-device ahci,id=ahci0 -device ide-hd,drive=hd0,bus=ahci0.0`.
 *
 * Standalone main: gcc -std=c11 -Wall -Wextra -Werror
 *   -fsanitize=address,undefined -Ikernel -Iarch/x86_64 -Idrivers
 *   tests/host/test_ahci.c drivers/ahci.c
 *   -o /tmp/test_ahci && /tmp/test_ahci */
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "ahci.h"
#include "log.h"

static int passed, failed;
#define CHECK(name, cond) do { \
    if (cond) { passed++; printf("PASS %s\n", name); } \
    else { failed++; printf("FAIL %s (line %d)\n", name, __LINE__); } \
} while (0)

/* --- Test doubles for ahci.c's external dependencies --- */

static pci_device_t fake_devs[4];
static int fake_ndevs;

int pci_scan(pci_device_t *out, int max)
{
    int n = fake_ndevs < max ? fake_ndevs : max;
    memcpy(out, fake_devs, (size_t)n * sizeof(*out));
    return n;
}

/* Minimal decode honouring the pci.h contract for the BAR shapes
 * used below (the real decoder is covered by test_pci.c). */
int pci_bar_decode(uint32_t bar_lo, uint32_t bar_hi, pci_bar_t *out)
{
    if (out == NULL || bar_lo == 0)
        return -1;
    memset(out, 0, sizeof(*out));
    if ((bar_lo & 1u) != 0) {
        out->is_io = 1;
        out->addr = bar_lo & ~3u;
        return 0;
    }
    uint32_t type = (bar_lo >> 1) & 3u;
    if (type == 3u)
        return -1;
    out->is_64 = type == 2u;
    out->prefetchable = (bar_lo & 8u) != 0;
    out->addr = bar_lo & ~0xFu;
    if (out->is_64)
        out->addr |= (uint64_t)bar_hi << 32;
    return 0;
}

static int fake_enable_calls;
void pci_enable_bus_master(const pci_device_t *dev)
{
    (void)dev;
    fake_enable_calls++;
}

uint64_t frames_alloc_contiguous(uint32_t n)
{
    (void)n;
    return 0; /* never reached: init fails before DMA allocation */
}

void *phys_ptr(uint64_t pa)
{
    (void)pa;
    return NULL;
}

void *kernel_mmio_map(uint64_t pa, uint64_t size)
{
    (void)pa; (void)size;
    return NULL; /* mapping failure path */
}

void klog(enum log_level level, const char *subsys, const char *fmt, ...)
{
    (void)level; (void)subsys; (void)fmt;
}

/* --- Pure helper tests --- */

static void test_fis_rw(void)
{
    uint8_t fis[AHCI_FIS_H2D_BYTES];
    memset(fis, 0xFF, sizeof(fis)); /* prove the encoder zeroes */
    ahci_fis_rw(fis, 0, 0x123456789ABCull, 128);
    CHECK("fis read type/c/cmd",
          fis[0] == 0x27 && fis[1] == 0x80 && fis[2] == 0x25);
    CHECK("fis read lba48 bytes",
          fis[4] == 0xBC && fis[5] == 0x9A && fis[6] == 0x78
          && fis[8] == 0x56 && fis[9] == 0x34 && fis[10] == 0x12);
    CHECK("fis read device lba mode", fis[7] == 0x40);
    CHECK("fis read count 128", fis[12] == 128 && fis[13] == 0);
    CHECK("fis read reserved zero",
          fis[3] == 0 && fis[11] == 0 && fis[14] == 0 && fis[15] == 0
          && fis[16] == 0 && fis[17] == 0 && fis[18] == 0
          && fis[19] == 0);

    ahci_fis_rw(fis, 1, 0, 65536);
    CHECK("fis write cmd", fis[2] == 0x35);
    CHECK("fis write count 65536 encodes 0",
          fis[12] == 0 && fis[13] == 0);
    CHECK("fis write lba zero",
          fis[4] == 0 && fis[5] == 0 && fis[6] == 0 && fis[8] == 0
          && fis[9] == 0 && fis[10] == 0);

    /* Bits above 48 are truncated, count is 16-bit. */
    ahci_fis_rw(fis, 0, 0xFFFF000000000001ull, 0x10001u);
    CHECK("fis lba truncated to 48 bits",
          fis[4] == 1 && fis[10] == 0);
    CHECK("fis count truncated to 16 bits",
          fis[12] == 1 && fis[13] == 0);

    ahci_fis_h2d(fis, (uint8_t)AHCI_ATA_IDENTIFY, 0, 0, 0);
    CHECK("fis identify",
          fis[0] == 0x27 && fis[1] == 0x80 && fis[2] == 0xEC
          && fis[7] == 0 && fis[12] == 0 && fis[13] == 0);
    ahci_fis_h2d(fis, (uint8_t)AHCI_ATA_FLUSH_CACHE_EXT, 0, 0, 0);
    CHECK("fis flush cache ext", fis[2] == 0xEA && fis[7] == 0);
}

static void test_cmd_header_dw0(void)
{
    CHECK("dw0 read 1 prdt",
          ahci_cmd_header_dw0(5, 0, 1) == (5u | (1u << 16)));
    CHECK("dw0 write sets W",
          ahci_cmd_header_dw0(5, 1, 1) == (5u | (1u << 6) | (1u << 16)));
    CHECK("dw0 flush no prdt", ahci_cmd_header_dw0(5, 0, 0) == 5u);
}

static void test_prdt_encode(void)
{
    ahci_prdt_entry_t e;
    memset(&e, 0xAA, sizeof(e));
    CHECK("prdt encode 64k above 4g",
          ahci_prdt_encode(&e, 0x100001000ull, 65536) == 0
          && e.dba == 0x1000u && e.dbau == 1u && e.reserved == 0
          && e.dbc == 65535u); /* byte count - 1, I bit clear */
    CHECK("prdt encode max 4m",
          ahci_prdt_encode(&e, 0x1000, 0x400000u) == 0
          && e.dbc == 0x3FFFFFu);
    CHECK("prdt encode 512",
          ahci_prdt_encode(&e, 0x2000, 512) == 0 && e.dbc == 511u);

    memset(&e, 0xAA, sizeof(e));
    CHECK("prdt reject zero bytes", ahci_prdt_encode(&e, 0x1000, 0) == -1);
    CHECK("prdt reject odd bytes", ahci_prdt_encode(&e, 0x1000, 511) == -1);
    CHECK("prdt reject over 4m",
          ahci_prdt_encode(&e, 0x1000, 0x400002u) == -1);
    CHECK("prdt reject odd pa", ahci_prdt_encode(&e, 0x1001, 512) == -1);
    CHECK("prdt reject null", ahci_prdt_encode(NULL, 0x1000, 512) == -1);
    CHECK("prdt entry untouched on failure",
          e.dba == 0xAAAAAAAAu && e.dbc == 0xAAAAAAAAu);
}

static void test_identify_sectors(void)
{
    uint16_t id[256];
    memset(id, 0, sizeof(id));
    CHECK("identify sectors zero", ahci_identify_sectors(id) == 0);

    id[60] = 0x5678; id[61] = 0x1234; /* LBA28 count 0x12345678 */
    CHECK("identify sectors lba28 fallback",
          ahci_identify_sectors(id) == 0x12345678ull);

    /* LBA48 supported (word 83 valid + bit 10) and non-zero: wins. */
    id[83] = 0x4400;
    id[100] = 0x789A; id[101] = 0x3456; id[102] = 0x0012; id[103] = 0;
    CHECK("identify sectors lba48",
          ahci_identify_sectors(id) == 0x123456789Aull);

    id[83] = 0x4000; /* valid but LBA48 bit clear */
    CHECK("identify sectors lba48 unsupported falls back",
          ahci_identify_sectors(id) == 0x12345678ull);

    id[83] = 0xC400; /* bit 10 set but validity bits wrong */
    CHECK("identify sectors word83 invalid falls back",
          ahci_identify_sectors(id) == 0x12345678ull);

    id[83] = 0x4400;
    id[100] = id[101] = id[102] = id[103] = 0;
    CHECK("identify sectors lba48 zero falls back",
          ahci_identify_sectors(id) == 0x12345678ull);
}

static void test_identify_logical_sector_size(void)
{
    uint16_t id[256];
    memset(id, 0, sizeof(id));
    CHECK("logical size default 512",
          ahci_identify_logical_sector_size(id) == 512u);

    id[106] = 0x4000; /* valid, bit 12 clear: 512 even if 117 set */
    id[117] = 2048;
    CHECK("logical size bit12 clear is 512",
          ahci_identify_logical_sector_size(id) == 512u);

    id[106] = 0x5000; /* valid + longer than 256 words */
    CHECK("logical size 4kn from word 117",
          ahci_identify_logical_sector_size(id) == 4096u);

    id[117] = 0; id[118] = 0;
    CHECK("logical size zero words falls back to 512",
          ahci_identify_logical_sector_size(id) == 512u);

    id[106] = 0x1000; /* bit 12 set but validity bits wrong */
    id[117] = 2048;
    CHECK("logical size word106 invalid is 512",
          ahci_identify_logical_sector_size(id) == 512u);
}

/* Pack a model string into IDENTIFY words 27..46 (space padded,
 * first char in the high byte), as a real device reports it. */
static void pack_model(uint16_t id[256], const char *s)
{
    char raw[AHCI_MODEL_MAX];
    memset(raw, ' ', sizeof(raw));
    size_t len = strlen(s);
    if (len > sizeof(raw))
        len = sizeof(raw);
    memcpy(raw, s, len);
    for (uint32_t i = 0; i < AHCI_MODEL_MAX / 2u; i++)
        id[27u + i] = (uint16_t)(((uint16_t)(uint8_t)raw[2u * i] << 8)
                                 | (uint8_t)raw[2u * i + 1u]);
}

static void test_identify_model(void)
{
    uint16_t id[256];
    char out[AHCI_MODEL_MAX + 1];
    memset(id, 0, sizeof(id));

    pack_model(id, "QEMU HARDDISK");
    ahci_identify_model(id, out);
    CHECK("model byte swap + trim", strcmp(out, "QEMU HARDDISK") == 0);

    pack_model(id, "  VBOX HARDDISK   ");
    ahci_identify_model(id, out);
    CHECK("model leading/trailing trim",
          strcmp(out, "VBOX HARDDISK") == 0);

    pack_model(id, "");
    ahci_identify_model(id, out);
    CHECK("model all spaces is empty", out[0] == '\0');

    memset(id, 0, sizeof(id)); /* all NUL words */
    ahci_identify_model(id, out);
    CHECK("model all nul is empty", out[0] == '\0');

    pack_model(id, "1234567890123456789012345678901234567890"); /* 40 */
    ahci_identify_model(id, out);
    CHECK("model exact 40 chars",
          strlen(out) == 40
          && strcmp(out, "1234567890123456789012345678901234567890") == 0);

    pack_model(id, "AB");
    id[28] = (uint16_t)(0x01u << 8 | 0x7Fu); /* control + DEL */
    ahci_identify_model(id, out);
    CHECK("model non-printable sanitised", strcmp(out, "AB??") == 0);
}

static void test_layouts(void)
{
    CHECK("cmd header size 32", sizeof(ahci_cmd_header_t) == 32);
    CHECK("cmd header offsets",
          offsetof(ahci_cmd_header_t, dw0) == 0
          && offsetof(ahci_cmd_header_t, prdbc) == 4
          && offsetof(ahci_cmd_header_t, ctba) == 8
          && offsetof(ahci_cmd_header_t, ctbau) == 12);
    CHECK("prdt entry size 16", sizeof(ahci_prdt_entry_t) == 16);
    CHECK("prdt offsets",
          offsetof(ahci_prdt_entry_t, dba) == 0
          && offsetof(ahci_prdt_entry_t, dbau) == 4
          && offsetof(ahci_prdt_entry_t, reserved) == 8
          && offsetof(ahci_prdt_entry_t, dbc) == 12);
    CHECK("cmd table header 128, prdt at 128",
          sizeof(ahci_cmd_table_t) == 128
          && offsetof(ahci_cmd_table_t, cfis) == 0
          && offsetof(ahci_cmd_table_t, acmd) == 64
          && offsetof(ahci_cmd_table_t, prdt) == 128);
    CHECK("chunk is bounce capacity",
          AHCI_CHUNK_SECTORS * BLOCK_SECTOR_SIZE == AHCI_BOUNCE_BYTES
          && AHCI_CHUNK_SECTORS == 128u);
}

static void test_init_rejection(void)
{
    blockdev_t out;
    memset(&out, 0, sizeof(out));
    memset(fake_devs, 0, sizeof(fake_devs));
    fake_ndevs = 0;
    fake_enable_calls = 0;

    CHECK("init null out", ahci_init(NULL) == BLOCK_ERR_INVAL);
    CHECK("not present before init", ahci_present() == 0);
    CHECK("model empty before init", ahci_model()[0] == '\0');
    CHECK("sectors zero before init", ahci_sectors() == 0);

    CHECK("init no pci devices nodev",
          ahci_init(&out) == BLOCK_ERR_NODEV);

    /* A storage controller that is not AHCI (IDE, prog-if 0x80). */
    fake_devs[0].class_code = 0x01;
    fake_devs[0].subclass = 0x01;
    fake_devs[0].prog_if = 0x80;
    fake_ndevs = 1;
    CHECK("init non-ahci controller nodev",
          ahci_init(&out) == BLOCK_ERR_NODEV);

    /* AHCI controller with no BAR5: unusable, not a crash. */
    fake_devs[0].subclass = AHCI_PCI_SUBCLASS;
    fake_devs[0].prog_if = AHCI_PCI_PROG_IF;
    fake_devs[0].bar[5] = 0;
    CHECK("init ahci without bar5 unsupp",
          ahci_init(&out) == BLOCK_ERR_UNSUPP);
    CHECK("bar5 rejection did not enable bus master",
          fake_enable_calls == 0);

    /* AHCI controller, BAR5 is I/O space: also unusable. */
    fake_devs[0].bar[5] = 0xC001;
    CHECK("init ahci io bar5 unsupp",
          ahci_init(&out) == BLOCK_ERR_UNSUPP);

    /* AHCI controller, BAR5 is 64-bit MMIO: rejected (see ahci.c). */
    fake_devs[0].bar[5] = 0xFEBF0004u;
    CHECK("init ahci 64-bit bar5 unsupp",
          ahci_init(&out) == BLOCK_ERR_UNSUPP);

    /* Valid 32-bit MMIO BAR5 but the mapping fails: NOMEM, and bus
     * mastering was enabled before mapping was attempted. */
    fake_devs[0].bar[5] = 0xFEBF0000u;
    CHECK("init ahci mmio map failure nomem",
          ahci_init(&out) == BLOCK_ERR_NOMEM);
    CHECK("bus master enabled before mmio map", fake_enable_calls == 1);
    CHECK("still not present after failures", ahci_present() == 0);
}

int main(void)
{
    test_fis_rw();
    test_cmd_header_dw0();
    test_prdt_encode();
    test_identify_sectors();
    test_identify_logical_sector_size();
    test_identify_model();
    test_layouts();
    test_init_rejection();
    printf("%d PASS / %d FAIL / 0 SKIP\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
