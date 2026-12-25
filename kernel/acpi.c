/* ACPI base parsing (M9). See acpi.h for the contract.
 *
 * Firmware data is untrusted: every field is read into a local buffer
 * through the reader callback, lengths are capped before use, pointer
 * arithmetic is overflow-checked, and checksums cover the full claimed
 * table length (chunked, no allocation). Nothing here dereferences a
 * firmware-supplied pointer directly. */
#include "acpi.h"

#ifndef ACPI_HOST_TEST
#include "kernel.h" /* phys_ptr, g_vmm, DIRECT_BASE, memcpy */
#endif

#define SDT_HDR_LEN   36u
#define RSDP_V1_LEN   20u
#define RSDP_V2_LEN   36u
#define MADT_HDR_LEN  44u /* SDT header + lapic addr + flags */
#define HPET_MIN_LEN  56u
#define MCFG_HDR_LEN  44u /* SDT header + 8 reserved bytes */
#define FADT_MIN_LEN  44u /* enough for the DSDT pointer at 40 */
#define CHUNK         256u

/* ---- small helpers (no libc: identical in kernel and host test) ---- */

static void zero(void *dst, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    for (uint32_t i = 0; i < n; i++)
        d[i] = 0;
}

static int sig_eq(const uint8_t *p, const char *sig)
{
    for (int i = 0; i < 4; i++)
        if (p[i] != (uint8_t)sig[i])
            return 0;
    return 1;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

/* pa + len must not wrap and pa must be a plausible table pointer. */
static int range_ok(uint64_t pa, uint32_t len)
{
    return pa != 0 && len != 0 && pa + len > pa;
}

static int read_exact(acpi_read_fn rd, void *ctx, uint64_t pa,
                      void *buf, uint32_t len)
{
    if (!range_ok(pa, len))
        return ACPI_ERR_POINTER;
    return rd(ctx, pa, buf, len) == 0 ? ACPI_OK : ACPI_ERR_READ;
}

/* Sum of `len` bytes at `pa` must be 0 mod 256 (ACPI checksum). */
static int checksum_ok(acpi_read_fn rd, void *ctx, uint64_t pa,
                       uint32_t len)
{
    uint8_t buf[CHUNK];
    uint32_t sum = 0;
    uint32_t done = 0;
    while (done < len) {
        uint32_t n = len - done;
        if (n > CHUNK)
            n = CHUNK;
        int rc = read_exact(rd, ctx, pa + done, buf, n);
        if (rc != ACPI_OK)
            return rc;
        for (uint32_t i = 0; i < n; i++)
            sum += buf[i];
        done += n;
    }
    return (sum & 0xFFu) == 0 ? ACPI_OK : ACPI_ERR_CHECKSUM;
}

/* Read + validate an SDT header and its full-table checksum.
 * On success hdr holds the 36-byte header and *len_out the length. */
static int read_sdt(acpi_read_fn rd, void *ctx, uint64_t pa,
                    uint8_t hdr[SDT_HDR_LEN], uint32_t *len_out)
{
    int rc = read_exact(rd, ctx, pa, hdr, SDT_HDR_LEN);
    if (rc != ACPI_OK)
        return rc;
    uint32_t len = rd32(hdr + 4);
    if (len < SDT_HDR_LEN || len > ACPI_MAX_TABLE_LEN)
        return ACPI_ERR_LENGTH;
    if (!range_ok(pa, len))
        return ACPI_ERR_POINTER;
    rc = checksum_ok(rd, ctx, pa, len);
    if (rc != ACPI_OK)
        return rc;
    *len_out = len;
    return ACPI_OK;
}

/* ---- per-table interpreters (header+checksum already validated) ---- */

static int parse_madt(acpi_read_fn rd, void *ctx, uint64_t pa,
                      uint32_t len, acpi_info_t *out)
{
    if (len < MADT_HDR_LEN)
        return ACPI_ERR_LENGTH;
    uint8_t fixed[8];
    int rc = read_exact(rd, ctx, pa + SDT_HDR_LEN, fixed, sizeof(fixed));
    if (rc != ACPI_OK)
        return rc;
    out->lapic_addr = rd32(fixed);
    out->madt_flags = rd32(fixed + 4);

    uint32_t off = MADT_HDR_LEN;
    while (off < len) {
        if (len - off < 2)
            return ACPI_ERR_MALFORMED; /* dangling byte(s) */
        uint8_t eh[2];
        rc = read_exact(rd, ctx, pa + off, eh, sizeof(eh));
        if (rc != ACPI_OK)
            return rc;
        uint8_t type = eh[0];
        uint32_t elen = eh[1];
        if (elen < 2 || elen > len - off)
            return ACPI_ERR_MALFORMED;
        uint8_t e[16];
        uint32_t want = elen < sizeof(e) ? elen : (uint32_t)sizeof(e);
        rc = read_exact(rd, ctx, pa + off, e, want);
        if (rc != ACPI_OK)
            return rc;
        switch (type) {
        case 0: /* Processor Local APIC */
            if (elen < 8)
                return ACPI_ERR_MALFORMED;
            if (rd32(e + 4) & 1u) {
                out->cpu_count++;
                if (out->cpu_stored < ACPI_MAX_CPUS) {
                    out->cpus[out->cpu_stored].apic_id = e[3];
                    out->cpus[out->cpu_stored].flags = rd32(e + 4);
                    out->cpu_stored++;
                }
            }
            if (rd32(e + 4) & 3u)
                out->cpu_present_count++;
            break;
        case 9: /* Processor Local x2APIC */
            if (elen < 16)
                return ACPI_ERR_MALFORMED;
            if (rd32(e + 8) & 1u) {
                out->cpu_count++;
                if (out->cpu_stored < ACPI_MAX_CPUS) {
                    out->cpus[out->cpu_stored].apic_id = rd32(e + 4);
                    out->cpus[out->cpu_stored].flags = rd32(e + 8);
                    out->cpu_stored++;
                }
            }
            if (rd32(e + 8) & 3u)
                out->cpu_present_count++;
            break;
        case 1: /* I/O APIC */
            if (elen < 12)
                return ACPI_ERR_MALFORMED;
            if (out->ioapic_count == 0) {
                out->ioapic_addr = rd32(e + 4);
                out->ioapic_gsi_base = rd32(e + 8);
            }
            if (out->ioapic_stored < ACPI_MAX_IOAPICS) {
                acpi_ioapic_t *io =
                    &out->ioapics[out->ioapic_stored++];
                io->id = e[2];
                io->addr = rd32(e + 4);
                io->gsi_base = rd32(e + 8);
            }
            out->ioapic_count++;
            break;
        case 2: /* Interrupt Source Override */
            if (elen < 10)
                return ACPI_ERR_MALFORMED;
            if (out->override_count < ACPI_MAX_OVERRIDES) {
                acpi_override_t *ov =
                    &out->overrides[out->override_count++];
                ov->bus = e[2];
                ov->source_irq = e[3];
                ov->gsi = rd32(e + 4);
                ov->flags = (uint16_t)(e[8] | ((uint16_t)e[9] << 8));
            }
            break;
        case 5: /* Local APIC Address Override */
            if (elen < 12)
                return ACPI_ERR_MALFORMED;
            if (rd64(e + 4) != 0)
                out->lapic_addr = rd64(e + 4);
            break;
        default: /* interrupt overrides, NMIs, ...: skip by length */
            break;
        }
        off += elen;
    }
    return ACPI_OK;
}

static int parse_hpet(acpi_read_fn rd, void *ctx, uint64_t pa,
                      uint32_t len, acpi_info_t *out)
{
    if (len < HPET_MIN_LEN)
        return ACPI_ERR_LENGTH;
    uint8_t gas[12]; /* event timer block GAS at offset 40 */
    int rc = read_exact(rd, ctx, pa + 40, gas, sizeof(gas));
    if (rc != ACPI_OK)
        return rc;
    out->hpet_present = 1;
    if (gas[0] == 0) /* system memory space */
        out->hpet_addr = rd64(gas + 4);
    return ACPI_OK;
}

static int parse_mcfg(acpi_read_fn rd, void *ctx, uint64_t pa,
                      uint32_t len, acpi_info_t *out)
{
    if (len < MCFG_HDR_LEN + 16 || ((len - MCFG_HDR_LEN) % 16u) != 0)
        return ACPI_ERR_LENGTH;
    uint8_t base[8];
    int rc = read_exact(rd, ctx, pa + MCFG_HDR_LEN, base, sizeof(base));
    if (rc != ACPI_OK)
        return rc;
    out->mcfg_present = 1;
    out->mcfg_base = rd64(base);
    return ACPI_OK;
}

static int parse_fadt(acpi_read_fn rd, void *ctx, uint64_t pa,
                      uint32_t len, acpi_info_t *out)
{
    if (len < FADT_MIN_LEN)
        return ACPI_ERR_LENGTH;
    uint8_t dsdt[4];
    int rc = read_exact(rd, ctx, pa + 40, dsdt, sizeof(dsdt));
    if (rc != ACPI_OK)
        return rc;
    out->fadt_present = 1;
    out->dsdt_addr = rd32(dsdt);
    if (len >= 148) { /* X_DSDT (ACPI 2.0+) wins when present */
        uint8_t xdsdt[8];
        rc = read_exact(rd, ctx, pa + 140, xdsdt, sizeof(xdsdt));
        if (rc != ACPI_OK)
            return rc;
        if (rd64(xdsdt) != 0)
            out->dsdt_addr = rd64(xdsdt);
    }
    return ACPI_OK;
}

/* Validate one root-SDT entry and interpret it if it is a known table
 * we have not seen yet. */
static int parse_table(acpi_read_fn rd, void *ctx, uint64_t pa,
                       acpi_info_t *out)
{
    uint8_t hdr[SDT_HDR_LEN];
    uint32_t len = 0;
    int rc = read_sdt(rd, ctx, pa, hdr, &len);
    if (rc != ACPI_OK)
        return rc;
    out->table_count++;

    if (sig_eq(hdr, "APIC")) {
        if (!(out->tables_found & ACPI_TABLE_MADT)) {
            rc = parse_madt(rd, ctx, pa, len, out);
            if (rc != ACPI_OK)
                return rc;
        }
        out->tables_found |= ACPI_TABLE_MADT;
    } else if (sig_eq(hdr, "HPET")) {
        if (!(out->tables_found & ACPI_TABLE_HPET)) {
            rc = parse_hpet(rd, ctx, pa, len, out);
            if (rc != ACPI_OK)
                return rc;
        }
        out->tables_found |= ACPI_TABLE_HPET;
    } else if (sig_eq(hdr, "MCFG")) {
        if (!(out->tables_found & ACPI_TABLE_MCFG)) {
            rc = parse_mcfg(rd, ctx, pa, len, out);
            if (rc != ACPI_OK)
                return rc;
        }
        out->tables_found |= ACPI_TABLE_MCFG;
    } else if (sig_eq(hdr, "FACP")) {
        if (!(out->tables_found & ACPI_TABLE_FADT)) {
            rc = parse_fadt(rd, ctx, pa, len, out);
            if (rc != ACPI_OK)
                return rc;
        }
        out->tables_found |= ACPI_TABLE_FADT;
    } else if (sig_eq(hdr, "SSDT")) {
        out->tables_found |= ACPI_TABLE_SSDT;
        out->ssdt_count++;
    } else if (sig_eq(hdr, "SRAT")) {
        out->tables_found |= ACPI_TABLE_SRAT;
    } else {
        out->unknown_count++;
    }
    return ACPI_OK;
}

int acpi_parse(acpi_read_fn rd, void *ctx, uint64_t rsdp_pa,
               acpi_info_t *out)
{
    if (rd == NULL || out == NULL || rsdp_pa == 0)
        return ACPI_ERR_ARG;
    zero(out, sizeof(*out));

    /* RSDP: 20-byte v1 part first (signature + checksum + revision). */
    uint8_t rsdp[RSDP_V2_LEN];
    int rc = read_exact(rd, ctx, rsdp_pa, rsdp, RSDP_V1_LEN);
    if (rc != ACPI_OK)
        goto fail;
    static const char rsdp_sig[8] = { 'R', 'S', 'D', ' ',
                                      'P', 'T', 'R', ' ' };
    for (int i = 0; i < 8; i++) {
        if (rsdp[i] != (uint8_t)rsdp_sig[i]) {
            rc = ACPI_ERR_SIGNATURE;
            goto fail;
        }
    }
    rc = checksum_ok(rd, ctx, rsdp_pa, RSDP_V1_LEN);
    if (rc != ACPI_OK)
        goto fail;
    out->revision = rsdp[15];
    out->rsdp_pa = rsdp_pa;

    uint64_t root_pa;
    if (out->revision >= 2) {
        rc = read_exact(rd, ctx, rsdp_pa + RSDP_V1_LEN,
                        rsdp + RSDP_V1_LEN, RSDP_V2_LEN - RSDP_V1_LEN);
        if (rc != ACPI_OK)
            goto fail;
        uint32_t rsdp_len = rd32(rsdp + 20);
        if (rsdp_len < RSDP_V2_LEN || rsdp_len > ACPI_MAX_RSDP_LEN) {
            rc = ACPI_ERR_LENGTH;
            goto fail;
        }
        rc = checksum_ok(rd, ctx, rsdp_pa, rsdp_len);
        if (rc != ACPI_OK)
            goto fail;
        root_pa = rd64(rsdp + 24); /* XSDT */
        out->using_xsdt = 1;
        if (root_pa == 0) { /* fall back to the 32-bit RSDT pointer */
            root_pa = rd32(rsdp + 16);
            out->using_xsdt = 0;
        }
    } else {
        root_pa = rd32(rsdp + 16); /* RSDT */
        out->using_xsdt = 0;
    }
    if (root_pa == 0) {
        rc = ACPI_ERR_POINTER;
        goto fail;
    }
    out->root_sdt_pa = root_pa;

    /* Root SDT: signature must match the pointer we followed. */
    uint8_t hdr[SDT_HDR_LEN];
    uint32_t root_len = 0;
    rc = read_sdt(rd, ctx, root_pa, hdr, &root_len);
    if (rc != ACPI_OK)
        goto fail;
    if (!sig_eq(hdr, out->using_xsdt ? "XSDT" : "RSDT")) {
        rc = ACPI_ERR_SIGNATURE;
        goto fail;
    }
    uint32_t entry_size = out->using_xsdt ? 8u : 4u;
    uint32_t entries_bytes = root_len - SDT_HDR_LEN;
    if (entries_bytes % entry_size != 0) {
        rc = ACPI_ERR_LENGTH;
        goto fail;
    }
    uint32_t count = entries_bytes / entry_size;
    if (count == 0 || count > ACPI_MAX_TABLES) {
        rc = count == 0 ? ACPI_ERR_MALFORMED : ACPI_ERR_LENGTH;
        goto fail;
    }

    for (uint32_t i = 0; i < count; i++) {
        uint8_t raw[8];
        rc = read_exact(rd, ctx,
                        root_pa + SDT_HDR_LEN + (uint64_t)i * entry_size,
                        raw, entry_size);
        if (rc != ACPI_OK)
            goto fail;
        uint64_t table_pa = out->using_xsdt ? rd64(raw) : rd32(raw);
        if (table_pa == 0) {
            rc = ACPI_ERR_POINTER;
            goto fail;
        }
        rc = parse_table(rd, ctx, table_pa, out);
        if (rc != ACPI_OK)
            goto fail;
    }
    return ACPI_OK;

fail:
    zero(out, sizeof(*out)); /* never hand back partial results */
    return rc;
}

/* ---- kernel wrapper ---- */

static acpi_info_t g_acpi_info;
static int g_acpi_valid;

#ifndef ACPI_HOST_TEST
/* Direct-map reader. main.c direct-maps only RAM-ish firmware regions
 * (conventional/loader/boot/runtime/ACPI) up to a 64 GiB cap, so:
 *  - reads past 64 GiB are refused outright;
 *  - every page spanned must be present in the direct map (checked via
 *    vmm_walk) before phys_ptr is dereferenced, turning a bogus or
 *    hole-pointing firmware pointer into ACPI_ERR_READ, not a fault.
 * Callers must run acpi_init only after the direct map is built. */
#define ACPI_PHYS_LIMIT (64ULL * 1024 * 1024 * 1024)

static int kernel_read(void *ctx, uint64_t pa, void *buf, uint32_t len)
{
    (void)ctx;
    if (len == 0 || pa >= ACPI_PHYS_LIMIT ||
        (uint64_t)len > ACPI_PHYS_LIMIT - pa)
        return -1;
    uint64_t first = pa & ~0xFFFULL;
    uint64_t last = (pa + len - 1) & ~0xFFFULL;
    for (uint64_t page = first;; page += 0x1000ULL) {
        uint64_t pte = 0;
        if (vmm_walk(&g_vmm, DIRECT_BASE + page, &pte, NULL) != 0 ||
            !(pte & VMM_PRESENT))
            return -1;
        if (page == last)
            break;
    }
    memcpy(buf, phys_ptr(pa), len);
    return 0;
}
#else
static int kernel_read(void *ctx, uint64_t pa, void *buf, uint32_t len)
{
    (void)ctx; (void)pa; (void)buf; (void)len;
    return -1; /* host test: no physical memory to read */
}
#endif

int acpi_init(uint64_t rsdp_pa)
{
    acpi_info_t info;
    int rc = acpi_parse(kernel_read, NULL, rsdp_pa, &info);
    if (rc != ACPI_OK) {
        g_acpi_valid = 0;
        return rc;
    }
    g_acpi_info = info;
    g_acpi_valid = 1;
    return ACPI_OK;
}

const acpi_info_t *acpi_info(void)
{
    return g_acpi_valid ? &g_acpi_info : NULL;
}
