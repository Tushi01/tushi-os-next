/* Host tests for kernel/acpi.c (compiled with -DACPI_HOST_TEST):
 * synthetic ACPI tables in a fake physical RAM buffer, served to the
 * parser through a bounds-checking reader. Valid tree must parse with
 * exact counts; every corruption must be a clean negative error.
 * Prints one line per check; SKIP is never a PASS. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "acpi.h"

static int passed, failed;
#define CHECK(name, cond) do { \
    if (cond) { passed++; printf("PASS %s\n", name); } \
    else { failed++; printf("FAIL %s (line %d)\n", name, __LINE__); } \
} while (0)

/* Fake physical RAM: physical address == offset into this buffer. */
#define RAM_SIZE (256u * 1024)
static uint8_t ram[RAM_SIZE];
static uint8_t snapshot[RAM_SIZE];

#define PA_RSDP 0x1000u
#define PA_XSDT 0x2000u
#define PA_RSDT 0x2800u
#define PA_MADT 0x3000u
#define PA_HPET 0x4000u
#define PA_MCFG 0x5000u
#define PA_FACP 0x6000u
#define PA_SSDT 0x7000u
#define PA_OEM  0x7800u

static int ram_read(void *ctx, uint64_t pa, void *buf, uint32_t len)
{
    (void)ctx;
    if (pa >= RAM_SIZE || len > RAM_SIZE - pa)
        return -1;
    memcpy(buf, ram + pa, len);
    return 0;
}

static int fail_read(void *ctx, uint64_t pa, void *buf, uint32_t len)
{
    (void)ctx; (void)pa; (void)buf; (void)len;
    return -1;
}

static void put32(uint32_t pa, uint32_t v)
{
    memcpy(ram + pa, &v, 4);
}
static void put64(uint32_t pa, uint64_t v)
{
    memcpy(ram + pa, &v, 8);
}

/* Set the checksum byte so the whole range sums to 0 mod 256. */
static void fix_checksum(uint32_t pa, uint32_t len, uint32_t cksum_off)
{
    ram[pa + cksum_off] = 0;
    uint32_t sum = 0;
    for (uint32_t i = 0; i < len; i++)
        sum += ram[pa + i];
    ram[pa + cksum_off] = (uint8_t)(0u - sum);
}

static void make_sdt(uint32_t pa, const char *sig, uint32_t len,
                     uint8_t revision)
{
    memset(ram + pa, 0, len);
    memcpy(ram + pa, sig, 4);
    put32(pa + 4, len);
    ram[pa + 8] = revision;
    memcpy(ram + pa + 10, "TUSHI ", 6);   /* OEMID */
    memcpy(ram + pa + 16, "TEST    ", 8); /* OEM table id */
    fix_checksum(pa, len, 9);
}

static void refix_sdt(uint32_t pa)
{
    uint32_t len;
    memcpy(&len, ram + pa + 4, 4);
    fix_checksum(pa, len, 9);
}

static void refix_rsdp(void)
{
    fix_checksum(PA_RSDP, 20, 8);
    fix_checksum(PA_RSDP, 36, 32);
}

/* MADT: 4 enabled CPUs, 1 online-capable-only, 1 I/O APIC, an
 * interrupt override (skipped), LAPIC address override. */
static void build_madt(void)
{
    uint32_t pa = PA_MADT;
    uint32_t len = 44 + 5 * 8 + 12 + 10 + 12;
    uint32_t off = 44;
    make_sdt(pa, "APIC", len, 4);
    put32(pa + 36, 0xFEE00000u); /* local APIC base */
    put32(pa + 40, 1);           /* flags: PCAT_COMPAT */
    for (int i = 0; i < 5; i++) { /* type 0, len 8 */
        ram[pa + off] = 0;
        ram[pa + off + 1] = 8;
        ram[pa + off + 2] = (uint8_t)i; /* ACPI processor id */
        ram[pa + off + 3] = (uint8_t)i; /* APIC id */
        put32(pa + off + 4, i < 4 ? 1u : 2u); /* enabled / online-capable */
        off += 8;
    }
    ram[pa + off] = 1; /* type 1 I/O APIC, len 12 */
    ram[pa + off + 1] = 12;
    ram[pa + off + 2] = 0; /* I/O APIC id */
    put32(pa + off + 4, 0xFEC00000u);
    put32(pa + off + 8, 0); /* GSI base */
    off += 12;
    ram[pa + off] = 2; /* type 2 interrupt source override, len 10 */
    ram[pa + off + 1] = 10;
    ram[pa + off + 2] = 0; /* bus: ISA */
    ram[pa + off + 3] = 0; /* source IRQ0 (PIT) */
    put32(pa + off + 4, 2); /* -> GSI 2, as on q35 */
    ram[pa + off + 8] = 0; /* flags: conforming polarity/trigger */
    ram[pa + off + 9] = 0;
    off += 10;
    ram[pa + off] = 5; /* type 5 LAPIC address override, len 12 */
    ram[pa + off + 1] = 12;
    put64(pa + off + 4, 0xFEE01000ULL);
    off += 12;
    refix_sdt(pa);
}

static void build_tree(void)
{
    memset(ram, 0, sizeof(ram));

    build_madt();

    make_sdt(PA_HPET, "HPET", 56, 1);
    put32(PA_HPET + 36, 0x8086a201u); /* hardware rev / comparators */
    ram[PA_HPET + 40] = 0;            /* GAS: system memory */
    ram[PA_HPET + 41] = 64;           /* bit width */
    put64(PA_HPET + 44, 0xFED00000ULL);
    refix_sdt(PA_HPET);

    make_sdt(PA_MCFG, "MCFG", 60, 1);
    put64(PA_MCFG + 44, 0xE0000000ULL); /* ECAM base */
    put32(PA_MCFG + 52, 0);             /* segment, bus range in +54.. */
    refix_sdt(PA_MCFG);

    make_sdt(PA_FACP, "FACP", 244, 6);
    put32(PA_FACP + 40, 0x9000u);       /* DSDT (32-bit) */
    put64(PA_FACP + 140, 0xA000ULL);    /* X_DSDT wins */
    refix_sdt(PA_FACP);

    make_sdt(PA_SSDT, "SSDT", 64, 2);
    make_sdt(PA_OEM, "OEMX", 48, 1);    /* unknown table */

    const uint32_t tables[] = { PA_MADT, PA_HPET, PA_MCFG,
                                PA_FACP, PA_SSDT, PA_OEM };
    const int n = 6;
    make_sdt(PA_XSDT, "XSDT", 36 + 8 * n, 1);
    for (int i = 0; i < n; i++)
        put64(PA_XSDT + 36 + 8 * i, tables[i]);
    refix_sdt(PA_XSDT);

    make_sdt(PA_RSDT, "RSDT", 36 + 4 * n, 1);
    for (int i = 0; i < n; i++)
        put32(PA_RSDT + 36 + 4 * i, tables[i]);
    refix_sdt(PA_RSDT);

    memset(ram + PA_RSDP, 0, 36);
    memcpy(ram + PA_RSDP, "RSD PTR ", 8);
    memcpy(ram + PA_RSDP + 9, "TUSHI ", 6);
    ram[PA_RSDP + 15] = 2;              /* revision 2 */
    put32(PA_RSDP + 16, 0);             /* RSDT pointer unused */
    put32(PA_RSDP + 20, 36);            /* length */
    put64(PA_RSDP + 24, PA_XSDT);
    refix_rsdp();

    memcpy(snapshot, ram, sizeof(ram));
}

static void restore(void)
{
    memcpy(ram, snapshot, sizeof(ram));
}

static int parse(acpi_info_t *info)
{
    return acpi_parse(ram_read, NULL, PA_RSDP, info);
}

int main(void)
{
    acpi_info_t info;
    build_tree();

    /* --- valid XSDT tree --- */
    CHECK("valid tree parses", parse(&info) == ACPI_OK);
    CHECK("revision/using_xsdt", info.revision == 2 && info.using_xsdt);
    CHECK("root/rsdp pa", info.root_sdt_pa == PA_XSDT &&
          info.rsdp_pa == PA_RSDP);
    CHECK("table counts", info.table_count == 6 &&
          info.ssdt_count == 1 && info.unknown_count == 1);
    CHECK("tables_found mask",
          info.tables_found == (ACPI_TABLE_MADT | ACPI_TABLE_HPET |
                                ACPI_TABLE_MCFG | ACPI_TABLE_FADT |
                                ACPI_TABLE_SSDT));
    CHECK("cpu counts", info.cpu_count == 4 &&
          info.cpu_present_count == 5);
    CHECK("ioapic", info.ioapic_count == 1 &&
          info.ioapic_addr == 0xFEC00000ULL && info.ioapic_gsi_base == 0);
    CHECK("lapic override applied", info.lapic_addr == 0xFEE01000ULL);
    CHECK("madt flags pcat", info.madt_flags == 1);
    CHECK("cpu apic ids stored", info.cpu_stored == 4 &&
          info.cpus[0].apic_id == 0 && info.cpus[3].apic_id == 3 &&
          (info.cpus[0].flags & 1u));
    CHECK("ioapic stored", info.ioapic_stored == 1 &&
          info.ioapics[0].addr == 0xFEC00000ULL &&
          info.ioapics[0].gsi_base == 0);
    CHECK("irq override stored", info.override_count == 1 &&
          info.overrides[0].bus == 0 &&
          info.overrides[0].source_irq == 0 &&
          info.overrides[0].gsi == 2 && info.overrides[0].flags == 0);
    CHECK("hpet", info.hpet_present && info.hpet_addr == 0xFED00000ULL);
    CHECK("mcfg", info.mcfg_present && info.mcfg_base == 0xE0000000ULL);
    CHECK("fadt/dsdt", info.fadt_present && info.dsdt_addr == 0xA000ULL);

    /* --- valid RSDT (ACPI 1.0) tree --- */
    restore();
    ram[PA_RSDP + 15] = 0;
    put32(PA_RSDP + 16, PA_RSDT);
    fix_checksum(PA_RSDP, 20, 8);
    CHECK("rsdt tree parses", parse(&info) == ACPI_OK &&
          !info.using_xsdt && info.revision == 0 &&
          info.root_sdt_pa == PA_RSDT && info.cpu_count == 4 &&
          info.table_count == 6);

    /* --- duplicate MADT is not double-counted --- */
    restore();
    put64(PA_XSDT + 36 + 8 * 5, PA_MADT); /* replace OEMX */
    refix_sdt(PA_XSDT);
    CHECK("duplicate madt counted once",
          parse(&info) == ACPI_OK && info.cpu_count == 4 &&
          info.table_count == 6 && info.unknown_count == 0);

    /* --- argument / reader failures --- */
    restore();
    CHECK("null reader rejected",
          acpi_parse(NULL, NULL, PA_RSDP, &info) == ACPI_ERR_ARG);
    CHECK("null out rejected",
          acpi_parse(ram_read, NULL, PA_RSDP, NULL) == ACPI_ERR_ARG);
    CHECK("zero rsdp rejected",
          acpi_parse(ram_read, NULL, 0, &info) == ACPI_ERR_ARG);
    CHECK("failing reader rejected",
          acpi_parse(fail_read, NULL, PA_RSDP, &info) == ACPI_ERR_READ);
    CHECK("rsdp outside ram rejected",
          acpi_parse(ram_read, NULL, RAM_SIZE - 4, &info) ==
          ACPI_ERR_READ);

    /* --- RSDP corruption --- */
    restore();
    ram[PA_RSDP] = 'X';
    CHECK("bad rsdp signature", parse(&info) == ACPI_ERR_SIGNATURE);
    restore();
    ram[PA_RSDP + 9] ^= 0xFF; /* OEMID byte: v1 checksum now wrong */
    CHECK("bad rsdp v1 checksum", parse(&info) == ACPI_ERR_CHECKSUM);
    restore();
    ram[PA_RSDP + 35] ^= 0xFF; /* reserved: extended checksum wrong */
    CHECK("bad rsdp ext checksum", parse(&info) == ACPI_ERR_CHECKSUM);
    restore();
    put32(PA_RSDP + 20, 20); /* v2 revision but v1 length */
    refix_rsdp();
    CHECK("rsdp length too small", parse(&info) == ACPI_ERR_LENGTH);
    restore();
    put32(PA_RSDP + 20, 0xFFFFFFFFu);
    refix_rsdp();
    CHECK("rsdp length huge", parse(&info) == ACPI_ERR_LENGTH);
    restore();
    put64(PA_RSDP + 24, 0);
    refix_rsdp();
    CHECK("null xsdt+rsdt pointers", parse(&info) == ACPI_ERR_POINTER);
    restore();
    put64(PA_RSDP + 24, 0x00F00000ULL); /* outside fake RAM */
    refix_rsdp();
    CHECK("xsdt outside ram", parse(&info) == ACPI_ERR_READ);
    restore();
    put64(PA_RSDP + 24, 0xFFFFFFFFFFFFFFF0ULL); /* wraps on +len */
    refix_rsdp();
    CHECK("xsdt pointer wraps", parse(&info) < 0);

    /* --- root SDT corruption --- */
    restore();
    memcpy(ram + PA_XSDT, "RSDT", 4);
    refix_sdt(PA_XSDT);
    CHECK("root signature mismatch", parse(&info) == ACPI_ERR_SIGNATURE);
    restore();
    put32(PA_XSDT + 4, 36 + 8 * 6 + 4); /* not a multiple of 8 */
    refix_sdt(PA_XSDT);
    CHECK("xsdt length misaligned", parse(&info) == ACPI_ERR_LENGTH);
    restore();
    put32(PA_XSDT + 4, ACPI_MAX_TABLE_LEN + 8);
    CHECK("xsdt length over cap", parse(&info) == ACPI_ERR_LENGTH);
    restore();
    put32(PA_XSDT + 4, 36); /* no entries */
    refix_sdt(PA_XSDT);
    CHECK("empty xsdt", parse(&info) == ACPI_ERR_MALFORMED);
    restore();
    put64(PA_XSDT + 36, 0);
    refix_sdt(PA_XSDT);
    CHECK("null table pointer", parse(&info) == ACPI_ERR_POINTER);
    restore();
    put64(PA_XSDT + 36, 0x00F00000ULL);
    refix_sdt(PA_XSDT);
    CHECK("table outside ram", parse(&info) == ACPI_ERR_READ);

    /* --- table corruption --- */
    restore();
    ram[PA_MADT + 50] ^= 0xFF;
    CHECK("bad madt checksum", parse(&info) == ACPI_ERR_CHECKSUM);
    CHECK("out zeroed on failure",
          info.cpu_count == 0 && info.table_count == 0 &&
          info.tables_found == 0);
    restore();
    ram[PA_MADT + 44 + 1] = 0; /* first entry length 0: would loop */
    refix_sdt(PA_MADT);
    CHECK("madt entry length zero", parse(&info) == ACPI_ERR_MALFORMED);
    restore();
    ram[PA_MADT + 44 + 1] = 0xFF; /* entry runs past table end */
    refix_sdt(PA_MADT);
    CHECK("madt entry overruns table",
          parse(&info) == ACPI_ERR_MALFORMED);
    restore();
    put32(PA_MADT + 4, 40); /* shorter than MADT fixed part */
    refix_sdt(PA_MADT);
    CHECK("madt truncated", parse(&info) == ACPI_ERR_LENGTH);
    restore();
    put32(PA_HPET + 4, 40);
    refix_sdt(PA_HPET);
    CHECK("hpet truncated", parse(&info) == ACPI_ERR_LENGTH);
    restore();
    put32(PA_MCFG + 4, 44); /* header only, no allocation entries */
    refix_sdt(PA_MCFG);
    CHECK("mcfg without entries", parse(&info) == ACPI_ERR_LENGTH);
    restore();
    put32(PA_FACP + 4, 40);
    refix_sdt(PA_FACP);
    CHECK("fadt truncated", parse(&info) == ACPI_ERR_LENGTH);

    /* --- deterministic mutation fuzz: never crash, never partial --- */
    {
        uint64_t rng = 0x9E3779B97F4A7C15ULL;
        int ok = 1;
        for (int i = 0; i < 4000; i++) {
            restore();
            rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
            uint32_t pa = 0x1000 + (uint32_t)(rng >> 33) % 0x7000;
            ram[pa] ^= (uint8_t)(rng >> 56) | 1u;
            int rc = parse(&info);
            if (rc > 0)
                ok = 0;
            if (rc < 0 && (info.cpu_count || info.table_count ||
                           info.tables_found))
                ok = 0; /* partial results leaked */
        }
        CHECK("mutation fuzz clean errors", ok);
    }

    /* --- kernel wrapper on host: no physical memory, clean failure --- */
    CHECK("acpi_info NULL before init", acpi_info() == NULL);
    CHECK("acpi_init fails cleanly on host",
          acpi_init(PA_RSDP) == ACPI_ERR_READ && acpi_info() == NULL);

    printf("ACPI-TESTS PASS=%d FAIL=%d SKIP=0\n", passed, failed);
    return failed ? 1 : 0;
}
