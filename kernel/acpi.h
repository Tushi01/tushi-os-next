/* ACPI table parsing (M9, base only): RSDP -> RSDT/XSDT -> MADT/HPET/
 * MCFG/FADT discovery. No SMP bring-up, no poweroff, no AML: this only
 * validates firmware tables and reports what is there.
 *
 * The parser is pure and host-testable: every byte of firmware data is
 * fetched through a caller-supplied reader callback, so untrusted
 * pointers/lengths never become direct dereferences. All lengths are
 * bounded, all checksums verified, and any malformed table fails the
 * whole parse with a negative error instead of yielding partial data.
 *
 * Kernel use: call acpi_init(boot_info.acpi_rsdp) AFTER the direct map
 * is built. The kernel reader serves reads from the direct map and
 * refuses any page that is not present there (see acpi.c), so a bogus
 * firmware pointer is a clean error, not a page fault. Assumption:
 * ACPI tables live in RAM-ish regions (ACPI reclaimable/NVS, runtime,
 * conventional) that main.c direct-maps; a table in a reserved/MMIO
 * hole is rejected by design. */
#ifndef TUSHI_KERNEL_ACPI_H
#define TUSHI_KERNEL_ACPI_H

#include <stddef.h>
#include <stdint.h>

/* Error codes (all negative; ACPI_OK == 0). */
#define ACPI_OK             0
#define ACPI_ERR_ARG       -1 /* NULL reader/out, zero RSDP address   */
#define ACPI_ERR_READ      -2 /* reader callback refused a read       */
#define ACPI_ERR_SIGNATURE -3 /* RSDP/root-table signature mismatch   */
#define ACPI_ERR_CHECKSUM  -4 /* RSDP or SDT checksum mismatch        */
#define ACPI_ERR_LENGTH    -5 /* length field out of bounds/misaligned*/
#define ACPI_ERR_POINTER   -6 /* null/overflowing table pointer       */
#define ACPI_ERR_MALFORMED -7 /* structurally invalid table content   */

/* Hard bounds on untrusted firmware data. */
#define ACPI_MAX_TABLES     256u          /* entries in RSDT/XSDT      */
#define ACPI_MAX_TABLE_LEN  (16u << 20)   /* per-table length cap      */
#define ACPI_MAX_RSDP_LEN   1024u         /* RSDP v2 length cap        */

/* tables_found bitmask bits. */
#define ACPI_TABLE_MADT (1u << 0) /* "APIC" */
#define ACPI_TABLE_HPET (1u << 1) /* "HPET" */
#define ACPI_TABLE_MCFG (1u << 2) /* "MCFG" */
#define ACPI_TABLE_FADT (1u << 3) /* "FACP" */
#define ACPI_TABLE_SSDT (1u << 4) /* "SSDT" (may appear several times) */
#define ACPI_TABLE_SRAT (1u << 5) /* "SRAT" */

/* MADT detail retained for APIC/SMP bring-up (M11 fase 4). Counts
 * (cpu_count etc.) cover every entry; the arrays keep the first
 * ACPI_MAX_* entries, which bounds what SMP will start. */
#define ACPI_MAX_CPUS      16u
#define ACPI_MAX_IOAPICS   4u
#define ACPI_MAX_OVERRIDES 16u

typedef struct {
    uint32_t apic_id;   /* local APIC / x2APIC id (enabled CPUs) */
    uint32_t flags;     /* MADT processor flags (bit0 enabled)    */
} acpi_cpu_t;

typedef struct {
    uint32_t id;
    uint32_t gsi_base;
    uint64_t addr;
} acpi_ioapic_t;

typedef struct {
    uint8_t  bus;       /* 0 = ISA */
    uint8_t  source_irq;
    uint16_t flags;     /* MPS polarity (bits0-1) / trigger (2-3);
                           0 = conforming (ISA: high, edge) */
    uint32_t gsi;
} acpi_override_t;

typedef struct {
    uint8_t  revision;        /* RSDP revision (0 = ACPI 1.0, 2 = 2.0+) */
    uint8_t  using_xsdt;      /* 1 if XSDT was used, 0 if RSDT          */
    uint8_t  hpet_present;
    uint8_t  mcfg_present;
    uint8_t  fadt_present;
    uint8_t  reserved[3];
    uint32_t tables_found;    /* ACPI_TABLE_* bitmask                   */
    uint32_t table_count;     /* validated tables in the root SDT       */
    uint32_t ssdt_count;
    uint32_t unknown_count;   /* validated tables we do not interpret   */
    uint32_t cpu_count;       /* MADT local APIC/x2APIC entries, enabled*/
    uint32_t cpu_present_count; /* enabled or online-capable            */
    uint32_t ioapic_count;    /* MADT I/O APIC entries                  */
    uint64_t rsdp_pa;
    uint64_t root_sdt_pa;     /* XSDT or RSDT physical address          */
    uint64_t lapic_addr;      /* MADT local APIC base (override applied)*/
    uint64_t ioapic_addr;     /* first I/O APIC base, 0 if none         */
    uint32_t ioapic_gsi_base; /* first I/O APIC GSI base                */
    uint64_t hpet_addr;       /* HPET registers (memory GAS), 0 if n/a  */
    uint64_t mcfg_base;       /* first MCFG ECAM base, 0 if none        */
    uint64_t dsdt_addr;       /* from FADT (X_DSDT preferred), 0 if n/a */
    uint32_t madt_flags;      /* MADT flags; bit0 = PCAT_COMPAT (8259) */
    uint32_t cpu_stored;      /* entries valid in cpus[] (<= cpu_count) */
    uint32_t ioapic_stored;
    uint32_t override_count;  /* interrupt source overrides stored     */
    acpi_cpu_t cpus[ACPI_MAX_CPUS];
    acpi_ioapic_t ioapics[ACPI_MAX_IOAPICS];
    acpi_override_t overrides[ACPI_MAX_OVERRIDES];
} acpi_info_t;

/* Physical-memory reader: copy `len` bytes at physical address `pa`
 * into `buf`. Return 0 on success, non-zero to refuse the read (out of
 * range, unmapped, ...). The parser never asks for more than
 * ACPI_MAX_TABLE_LEN bytes in one call and chunks checksum reads. */
typedef int (*acpi_read_fn)(void *ctx, uint64_t pa, void *buf,
                            uint32_t len);

/* Parse and validate the ACPI table tree rooted at `rsdp_pa`.
 * On success returns ACPI_OK and fills *out. On failure returns a
 * negative ACPI_ERR_* and zeroes *out (no partial results). Strict:
 * one malformed/checksum-bad table in the root SDT fails the parse.
 * Duplicate MADT/HPET/MCFG/FADT tables are counted in table_count but
 * only the first of each is interpreted. */
int acpi_parse(acpi_read_fn rd, void *ctx, uint64_t rsdp_pa,
               acpi_info_t *out);

/* Kernel wrapper: parse via the direct map (phys_ptr) and remember the
 * result. Must be called after the direct map exists. Returns the
 * acpi_parse result. With ACPI_HOST_TEST there is no physical memory,
 * so acpi_init always fails cleanly with ACPI_ERR_READ. */
int acpi_init(uint64_t rsdp_pa);

/* Result of the last successful acpi_init, or NULL if none/failed. */
const acpi_info_t *acpi_info(void);

#endif
