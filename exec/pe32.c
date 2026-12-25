/* Pure PE32+ parser: see pe32.h.  No libc, own loops only, so the
 * same object links into the freestanding kernel and host tests. */
#include "pe32.h"

/* ---- little-endian readers; callers guarantee the range is inside
 * the buffer (checked against size or via pe32_rva_to_offset). ---- */
static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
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

static int is_pow2(uint32_t v)
{
    return v != 0 && (v & (v - 1)) == 0;
}
static uint64_t align_up64(uint64_t v, uint64_t a)
{
    return (v + a - 1) & ~(a - 1);
}

uint32_t pe32_section_span(const pe32_section_t *sec)
{
    return sec->vsize > sec->raw_size ? sec->vsize : sec->raw_size;
}

/* Page-rounded virtual footprint [va, va+foot) of a section. */
static uint64_t section_footprint(const pe32_section_t *sec)
{
    return align_up64(pe32_section_span(sec), 0x1000);
}

int pe32_parse(const uint8_t *buf, uint64_t size, pe32_info_t *info,
               pe32_section_t *secs)
{
    if (!buf || !info || !secs)
        return PE32_ERR_ARG;
    /* File offsets in PE are 32-bit; a bigger file cannot be mapped
     * through this API and is refused rather than truncated. */
    if (size > 0xffffffffULL)
        return PE32_ERR_TRUNC;
    if (size < 0x40)
        return PE32_ERR_TRUNC;
    if (buf[0] != 'M' || buf[1] != 'Z')
        return PE32_ERR_MZ;

    uint32_t lfanew = rd32(buf + 0x3c);
    /* NT headers: signature(4) + COFF(20) must fit, and must not
     * overlap the DOS header. */
    if (lfanew < 0x40 || (uint64_t)lfanew + 24 > size)
        return PE32_ERR_LFANEW;
    const uint8_t *nt = buf + lfanew;
    if (nt[0] != 'P' || nt[1] != 'E' || nt[2] != 0 || nt[3] != 0)
        return PE32_ERR_SIG;
    const uint8_t *coff = nt + 4;
    if (rd16(coff + 0) != PE32_MACHINE_X86_64)
        return PE32_ERR_MACHINE;
    uint32_t nsec = rd16(coff + 2);
    if (nsec < 1 || nsec > PE32_MAX_SECTIONS)
        return PE32_ERR_SECTIONS;
    uint32_t opt_size = rd16(coff + 16);
    /* PE32+ optional header fixed part is 112 bytes before the data
     * directories; anything smaller cannot hold the fields we read,
     * anything huge is not a real header. */
    if (opt_size < 112 || opt_size > 112 + 16 * 8)
        return PE32_ERR_OPT_SIZE;
    uint64_t opt_off = (uint64_t)lfanew + 24;
    uint64_t sec_off = opt_off + opt_size;
    if (sec_off + (uint64_t)nsec * 40 > size)
        return PE32_ERR_TRUNC;
    const uint8_t *opt = buf + opt_off;
    if (rd16(opt + 0) != PE32_OPT_MAGIC_PE32PLUS)
        return PE32_ERR_OPT_MAGIC;

    uint32_t entry_rva = rd32(opt + 16);
    uint64_t image_base = rd64(opt + 24);
    uint32_t sect_align = rd32(opt + 32);
    uint32_t file_align = rd32(opt + 36);
    uint32_t image_size = rd32(opt + 56);
    uint32_t headers_size = rd32(opt + 60);
    uint32_t dll_chars = rd16(opt + 70);
    uint32_t num_dirs = rd32(opt + 108);

    if (!is_pow2(sect_align) || sect_align < 0x1000 || sect_align > 0x10000)
        return PE32_ERR_ALIGN;
    if (file_align != 0 &&
        (!is_pow2(file_align) || file_align < 512 || file_align > 0x10000))
        return PE32_ERR_ALIGN;
    if (num_dirs > 16)
        return PE32_ERR_OPT_SIZE;

    if (image_size == 0 || (image_size & 0xfff) != 0 ||
        image_size > PE32_MAX_IMAGE_SIZE)
        return PE32_ERR_IMAGE_SIZE;
    /* Headers must cover DOS+NT+optional+section table, fit in the
     * file and in the image. */
    if (headers_size < sec_off + (uint64_t)nsec * 40 ||
        headers_size > size || headers_size > image_size)
        return PE32_ERR_HEADERS;
    /* Preferred base: 64 KiB aligned (PE spec), canonical user space,
     * whole image below the user limit, no wrap. */
    if (image_base == 0 || (image_base & 0xffff) != 0 ||
        image_base >= 0x0000800000000000ULL ||
        (uint64_t)image_size > 0x0000800000000000ULL - image_base)
        return PE32_ERR_IMAGE_BASE;

    /* Data directories: read only those the header actually carries. */
    uint32_t dir_rva[16] = {0};
    uint32_t dir_size[16] = {0};
    for (uint32_t i = 0; i < num_dirs; i++) {
        uint64_t d = 112 + (uint64_t)i * 8;
        if (d + 8 > opt_size)
            break;
        dir_rva[i] = rd32(opt + d);
        dir_size[i] = rd32(opt + d + 4);
    }
    /* The directories we act on must be internally consistent and
     * inside the image.  (The certificate directory, index 4, is a
     * file offset, not an RVA, and is ignored entirely.) */
    static const uint8_t checked_dirs[] = {PE32_DIR_EXPORT, PE32_DIR_IMPORT,
                                           PE32_DIR_RELOC, PE32_DIR_TLS};
    for (size_t k = 0; k < sizeof(checked_dirs); k++) {
        uint32_t i = checked_dirs[k];
        if ((dir_rva[i] == 0) != (dir_size[i] == 0) && i != PE32_DIR_TLS)
            return PE32_ERR_DIR;
        if (dir_rva[i] != 0 &&
            ((uint64_t)dir_rva[i] + dir_size[i] > image_size ||
             dir_rva[i] < headers_size))
            return PE32_ERR_DIR;
    }

    /* Sections. */
    for (uint32_t i = 0; i < nsec; i++) {
        const uint8_t *s = buf + sec_off + (uint64_t)i * 40;
        pe32_section_t *out = &secs[i];
        for (int j = 0; j < 8; j++)
            out->name[j] = (char)s[j];
        out->name[8] = '\0';
        out->vsize = rd32(s + 8);
        out->va = rd32(s + 12);
        out->raw_size = rd32(s + 16);
        out->raw_ptr = rd32(s + 20);
        out->chars = rd32(s + 36);

        if ((out->chars & PE32_SCN_MEM_WRITE) &&
            (out->chars & PE32_SCN_MEM_EXECUTE))
            return PE32_ERR_SECTION_WX;
        /* VA 0 would cover the headers page; unaligned VA cannot be
         * page-mapped with its own permissions. */
        if (out->va == 0 || (out->va & 0xfff) != 0 ||
            out->va >= image_size || out->va < headers_size)
            return PE32_ERR_SECTION_VA;
        uint64_t foot = section_footprint(out);
        if (foot == 0 || (uint64_t)out->va + foot > image_size)
            return PE32_ERR_SECTION_VA;
        if (out->raw_size != 0) {
            /* Raw data after the headers, fully inside the file, and
             * not spilling past the section's own mapped pages. */
            if (out->raw_ptr < headers_size ||
                (uint64_t)out->raw_ptr + out->raw_size > size ||
                (uint64_t)out->raw_size > foot)
                return PE32_ERR_SECTION_RAW;
        } else if (out->raw_ptr != 0 && out->raw_ptr > size) {
            return PE32_ERR_SECTION_RAW;
        }
    }
    /* Pairwise overlap, virtual footprints and raw ranges. */
    for (uint32_t i = 0; i < nsec; i++) {
        for (uint32_t j = i + 1; j < nsec; j++) {
            uint64_t a0 = secs[i].va, a1 = a0 + section_footprint(&secs[i]);
            uint64_t b0 = secs[j].va, b1 = b0 + section_footprint(&secs[j]);
            if (a0 < b1 && b0 < a1)
                return PE32_ERR_SECTION_OVERLAP;
            if (secs[i].raw_size && secs[j].raw_size) {
                uint64_t r0 = secs[i].raw_ptr;
                uint64_t r1 = r0 + secs[i].raw_size;
                uint64_t s0 = secs[j].raw_ptr;
                uint64_t s1 = s0 + secs[j].raw_size;
                if (r0 < s1 && s0 < r1)
                    return PE32_ERR_SECTION_OVERLAP;
            }
        }
    }

    /* Entry point: inside the raw (file-backed) part of an executable
     * section.  A DLL with entry 0 is refused too: our loader wants a
     * real entry for every image it maps (DllEntry is not called in
     * M6, but the RVA must still be sane). */
    if (entry_rva == 0)
        return PE32_ERR_ENTRY;
    int entry_ok = 0;
    for (uint32_t i = 0; i < nsec; i++) {
        if (!(secs[i].chars & PE32_SCN_MEM_EXECUTE))
            continue;
        if (entry_rva >= secs[i].va &&
            (uint64_t)(entry_rva - secs[i].va) < secs[i].raw_size)
            entry_ok = 1;
    }
    if (!entry_ok)
        return PE32_ERR_ENTRY;

    info->image_base = image_base;
    info->image_size = image_size;
    info->entry_rva = entry_rva;
    info->headers_size = headers_size;
    info->section_count = nsec;
    info->import_rva = dir_rva[PE32_DIR_IMPORT];
    info->import_size = dir_size[PE32_DIR_IMPORT];
    info->export_rva = dir_rva[PE32_DIR_EXPORT];
    info->export_size = dir_size[PE32_DIR_EXPORT];
    info->reloc_rva = dir_rva[PE32_DIR_RELOC];
    info->reloc_size = dir_size[PE32_DIR_RELOC];
    info->tls_rva = dir_rva[PE32_DIR_TLS];
    info->dll_chars = dll_chars;
    return 0;
}

/* Locate the raw-backed region containing rva: headers or one
 * section's raw data.  On success *off_out is the file offset and
 * *avail_out how many backed bytes remain from rva. */
static int rva_region(const pe32_info_t *info, const pe32_section_t *secs,
                      uint32_t rva, uint32_t *off_out, uint32_t *avail_out)
{
    if (rva < info->headers_size) {
        *off_out = rva;
        *avail_out = info->headers_size - rva;
        return 0;
    }
    for (uint32_t i = 0; i < info->section_count &&
                          i < PE32_MAX_SECTIONS; i++) {
        if (rva >= secs[i].va &&
            (uint64_t)(rva - secs[i].va) < secs[i].raw_size) {
            uint32_t delta = rva - secs[i].va;
            uint64_t off = (uint64_t)secs[i].raw_ptr + delta;
            if (off > 0xffffffffULL)
                return PE32_ERR_RVA;
            *off_out = (uint32_t)off;
            *avail_out = secs[i].raw_size - delta;
            return 0;
        }
    }
    return PE32_ERR_RVA;
}

int pe32_rva_to_offset(const pe32_info_t *info, const pe32_section_t *secs,
                       uint32_t rva, uint32_t len, uint32_t *off_out)
{
    if (!info || !secs || !off_out)
        return PE32_ERR_ARG;
    if (len == 0) {
        /* Position check: rva may sit exactly at a region end. */
        if (rva <= info->headers_size) {
            *off_out = rva;
            return 0;
        }
        for (uint32_t i = 0; i < info->section_count &&
                              i < PE32_MAX_SECTIONS; i++) {
            if (rva >= secs[i].va &&
                (uint64_t)(rva - secs[i].va) <= secs[i].raw_size) {
                uint64_t off =
                    (uint64_t)secs[i].raw_ptr + (rva - secs[i].va);
                if (off > 0xffffffffULL)
                    return PE32_ERR_RVA;
                *off_out = (uint32_t)off;
                return 0;
            }
        }
        return PE32_ERR_RVA;
    }
    uint32_t off, avail;
    int rc = rva_region(info, secs, rva, &off, &avail);
    if (rc != 0)
        return rc;
    if (len > avail)
        return PE32_ERR_RVA;
    *off_out = off;
    return 0;
}

/* Read a NUL-terminated printable-ASCII string at rva, fully inside
 * raw data.  Returns a pointer into buf. */
static int read_cstr(const uint8_t *buf, uint64_t size,
                     const pe32_info_t *info, const pe32_section_t *secs,
                     uint32_t rva, const char **out)
{
    uint32_t off, avail;
    if (rva_region(info, secs, rva, &off, &avail) != 0)
        return PE32_ERR_RVA;
    if ((uint64_t)off + avail > size)
        return PE32_ERR_TRUNC;
    for (uint32_t i = 0; i < avail; i++) {
        uint8_t c = buf[off + i];
        if (c == 0) {
            if (i == 0)
                return PE32_ERR_IMPORT_NAME; /* empty name */
            *out = (const char *)(buf + off);
            return 0;
        }
        if (c < 0x20 || c > 0x7e)
            return PE32_ERR_IMPORT_NAME;
    }
    return PE32_ERR_IMPORT_NAME; /* unterminated within raw data */
}

int pe32_reloc_foreach(const uint8_t *buf, uint64_t size,
                       const pe32_info_t *info, const pe32_section_t *secs,
                       int (*cb)(void *ctx, uint32_t rva, int type),
                       void *ctx)
{
    if (!buf || !info || !secs || !cb)
        return PE32_ERR_ARG;
    if (info->reloc_rva == 0)
        return info->reloc_size == 0 ? 0 : PE32_ERR_DIR;

    uint32_t consumed = 0;
    while (consumed < info->reloc_size) {
        if (info->reloc_size - consumed < 8)
            return PE32_ERR_RELOC;
        uint32_t block_rva = info->reloc_rva + consumed;
        uint32_t off;
        int rc = pe32_rva_to_offset(info, secs, block_rva, 8, &off);
        if (rc != 0)
            return rc;
        if ((uint64_t)off + 8 > size)
            return PE32_ERR_TRUNC;
        uint32_t page_rva = rd32(buf + off);
        uint32_t block_size = rd32(buf + off + 4);
        if (block_size < 8 || (block_size & 1) != 0 ||
            block_size > info->reloc_size - consumed)
            return PE32_ERR_RELOC;
        if ((page_rva & 0xfff) != 0 || page_rva >= info->image_size)
            return PE32_ERR_RELOC;
        rc = pe32_rva_to_offset(info, secs, block_rva, block_size, &off);
        if (rc != 0)
            return rc;
        if ((uint64_t)off + block_size > size)
            return PE32_ERR_TRUNC;
        uint32_t entries = (block_size - 8) / 2;
        for (uint32_t i = 0; i < entries; i++) {
            uint16_t e = rd16(buf + off + 8 + (uint64_t)i * 2);
            uint32_t type = e >> 12;
            uint32_t target = page_rva + (e & 0xfff);
            if (type == 0)
                continue; /* ABSOLUTE: padding */
            if (type != 10)
                return PE32_ERR_RELOC_TYPE;
            /* Target must be an 8-byte slot inside a section's
             * virtual span (headers are never relocated). */
            if ((uint64_t)target + 8 > info->image_size)
                return PE32_ERR_RELOC;
            int inside = 0;
            for (uint32_t s = 0; s < info->section_count; s++) {
                if (target >= secs[s].va &&
                    (uint64_t)(target - secs[s].va) + 8 <=
                        pe32_section_span(&secs[s]))
                    inside = 1;
            }
            if (!inside)
                return PE32_ERR_RELOC;
            rc = cb(ctx, target, (int)type);
            if (rc != 0)
                return rc;
        }
        consumed += block_size;
    }
    return 0;
}

#define PE32_MAX_IMPORT_DLLS 256
#define PE32_MAX_IMPORT_THUNKS 4096

int pe32_import_foreach(const uint8_t *buf, uint64_t size,
                        const pe32_info_t *info, const pe32_section_t *secs,
                        int (*cb)(void *ctx, const pe32_import_dll_t *dll),
                        void *ctx)
{
    if (!buf || !info || !secs || !cb)
        return PE32_ERR_ARG;
    if (info->import_rva == 0)
        return info->import_size == 0 ? 0 : PE32_ERR_DIR;

    for (uint32_t i = 0; i < PE32_MAX_IMPORT_DLLS; i++) {
        uint64_t desc_rva64 = (uint64_t)info->import_rva + (uint64_t)i * 20;
        if (desc_rva64 > 0xffffffffULL)
            return PE32_ERR_IMPORT;
        uint32_t off;
        int rc = pe32_rva_to_offset(info, secs, (uint32_t)desc_rva64, 20,
                                    &off);
        if (rc != 0)
            return rc; /* ran off raw data: no terminator */
        if ((uint64_t)off + 20 > size)
            return PE32_ERR_TRUNC;
        uint32_t ilt = rd32(buf + off + 0);
        uint32_t name_rva = rd32(buf + off + 12);
        uint32_t iat = rd32(buf + off + 16);
        if (ilt == 0 && name_rva == 0 && iat == 0 &&
            rd32(buf + off + 4) == 0 && rd32(buf + off + 8) == 0)
            return 0; /* terminator */
        if (name_rva == 0 || iat == 0)
            return PE32_ERR_IMPORT;
        if (iat >= info->image_size ||
            (ilt != 0 && ilt >= info->image_size))
            return PE32_ERR_IMPORT;
        pe32_import_dll_t dll;
        rc = read_cstr(buf, size, info, secs, name_rva, &dll.dll_name);
        if (rc != 0)
            return rc == PE32_ERR_IMPORT_NAME ? rc : PE32_ERR_IMPORT_NAME;
        dll.ilt_rva = ilt;
        dll.iat_rva = iat;
        rc = cb(ctx, &dll);
        if (rc != 0)
            return rc;
    }
    return PE32_ERR_IMPORT; /* no terminator within the cap */
}

int pe32_import_thunk_foreach(
    const uint8_t *buf, uint64_t size, const pe32_info_t *info,
    const pe32_section_t *secs, const pe32_import_dll_t *dll,
    int (*cb)(void *ctx, uint32_t iat_rva, const char *name,
              uint16_t ordinal, int by_ordinal),
    void *ctx)
{
    if (!buf || !info || !secs || !dll || !cb)
        return PE32_ERR_ARG;
    if (dll->iat_rva == 0)
        return PE32_ERR_IMPORT;
    uint32_t table_rva = dll->ilt_rva ? dll->ilt_rva : dll->iat_rva;

    for (uint32_t i = 0; i < PE32_MAX_IMPORT_THUNKS; i++) {
        uint64_t slot_rva64 = (uint64_t)table_rva + (uint64_t)i * 8;
        uint64_t iat_rva64 = (uint64_t)dll->iat_rva + (uint64_t)i * 8;
        if (slot_rva64 > 0xffffffffULL || iat_rva64 + 8 > info->image_size)
            return PE32_ERR_IMPORT;
        uint32_t off;
        int rc = pe32_rva_to_offset(info, secs, (uint32_t)slot_rva64, 8,
                                    &off);
        if (rc != 0)
            return rc;
        if ((uint64_t)off + 8 > size)
            return PE32_ERR_TRUNC;
        uint64_t thunk = rd64(buf + off);
        if (thunk == 0)
            return 0; /* terminator */
        if (thunk & 0x8000000000000000ULL) {
            rc = cb(ctx, (uint32_t)iat_rva64, NULL,
                    (uint16_t)(thunk & 0xffff), 1);
        } else {
            if (thunk > 0x7fffffffULL || thunk >= info->image_size)
                return PE32_ERR_IMPORT;
            /* Hint/name: u16 hint, then the ASCII name.  The name
             * itself is bounds-checked by read_cstr; the hint must
             * be raw-backed too. */
            uint32_t hint_off;
            rc = pe32_rva_to_offset(info, secs, (uint32_t)thunk, 2,
                                    &hint_off);
            if (rc != 0)
                return rc;
            const char *name;
            rc = read_cstr(buf, size, info, secs, (uint32_t)thunk + 2,
                           &name);
            if (rc != 0)
                return PE32_ERR_IMPORT_NAME;
            rc = cb(ctx, (uint32_t)iat_rva64, name, 0, 0);
        }
        if (rc != 0)
            return rc;
    }
    return PE32_ERR_IMPORT; /* no terminator within the cap */
}

/* Parsed export directory header + array offsets. */
typedef struct {
    uint32_t base, num_funcs, num_names;
    uint32_t funcs_off, names_off, ords_off;
} export_dir_t;

static int parse_export_dir(const uint8_t *buf, uint64_t size,
                            const pe32_info_t *info,
                            const pe32_section_t *secs, export_dir_t *ed)
{
    if (info->export_rva == 0)
        return PE32_ERR_EXPORT_NOT_FOUND;
    uint32_t off;
    int rc = pe32_rva_to_offset(info, secs, info->export_rva, 40, &off);
    if (rc != 0)
        return rc;
    if ((uint64_t)off + 40 > size)
        return PE32_ERR_TRUNC;
    ed->base = rd32(buf + off + 16);
    ed->num_funcs = rd32(buf + off + 20);
    ed->num_names = rd32(buf + off + 24);
    uint32_t addr_funcs = rd32(buf + off + 28);
    uint32_t addr_names = rd32(buf + off + 32);
    uint32_t addr_ords = rd32(buf + off + 36);
    if (ed->num_funcs == 0 || ed->num_funcs > 8192 ||
        ed->num_names > ed->num_funcs)
        return PE32_ERR_EXPORT;
    rc = pe32_rva_to_offset(info, secs, addr_funcs,
                            ed->num_funcs * 4, &ed->funcs_off);
    if (rc != 0)
        return PE32_ERR_EXPORT;
    if ((uint64_t)ed->funcs_off + (uint64_t)ed->num_funcs * 4 > size)
        return PE32_ERR_TRUNC;
    if (ed->num_names != 0) {
        rc = pe32_rva_to_offset(info, secs, addr_names,
                                ed->num_names * 4, &ed->names_off);
        if (rc != 0)
            return PE32_ERR_EXPORT;
        rc = pe32_rva_to_offset(info, secs, addr_ords,
                                ed->num_names * 2, &ed->ords_off);
        if (rc != 0)
            return PE32_ERR_EXPORT;
        if ((uint64_t)ed->names_off + (uint64_t)ed->num_names * 4 > size ||
            (uint64_t)ed->ords_off + (uint64_t)ed->num_names * 2 > size)
            return PE32_ERR_TRUNC;
    }
    return 0;
}

static int export_func_at(const uint8_t *buf, const pe32_info_t *info,
                          const pe32_section_t *secs,
                          const export_dir_t *ed, uint32_t index,
                          uint32_t *func_rva_out)
{
    uint32_t func_rva = rd32(buf + ed->funcs_off + (uint64_t)index * 4);
    if (func_rva == 0)
        return PE32_ERR_EXPORT_NOT_FOUND;
    /* A function RVA inside the export directory itself is a
     * forwarder string ("OTHERDLL.Func"), which we do not support. */
    if (func_rva >= info->export_rva &&
        (uint64_t)(func_rva - info->export_rva) < info->export_size)
        return PE32_ERR_EXPORT_FORWARDER;
    if (func_rva >= info->image_size)
        return PE32_ERR_EXPORT;
    int inside = 0;
    for (uint32_t s = 0; s < info->section_count; s++) {
        if (func_rva >= secs[s].va &&
            (uint64_t)(func_rva - secs[s].va) <
                pe32_section_span(&secs[s]))
            inside = 1;
    }
    if (!inside)
        return PE32_ERR_EXPORT;
    *func_rva_out = func_rva;
    return 0;
}

int pe32_export_lookup(const uint8_t *buf, uint64_t size,
                       const pe32_info_t *info, const pe32_section_t *secs,
                       const char *name, uint32_t *func_rva_out)
{
    if (!buf || !info || !secs || !name || !func_rva_out)
        return PE32_ERR_ARG;
    export_dir_t ed;
    int rc = parse_export_dir(buf, size, info, secs, &ed);
    if (rc != 0)
        return rc;
    /* Names are supposed to be sorted; we linear-scan anyway so a
     * hostile unsorted table cannot hide an entry from the loader
     * (counts are capped at 8192, this is a load-time path). */
    for (uint32_t i = 0; i < ed.num_names; i++) {
        uint32_t name_rva = rd32(buf + ed.names_off + (uint64_t)i * 4);
        const char *candidate;
        rc = read_cstr(buf, size, info, secs, name_rva, &candidate);
        if (rc != 0)
            return PE32_ERR_EXPORT;
        uint32_t j = 0;
        while (name[j] != '\0' && candidate[j] == name[j])
            j++;
        if (name[j] == '\0' && candidate[j] == '\0') {
            uint16_t index = rd16(buf + ed.ords_off + (uint64_t)i * 2);
            if (index >= ed.num_funcs)
                return PE32_ERR_EXPORT;
            return export_func_at(buf, info, secs, &ed, index,
                                  func_rva_out);
        }
    }
    return PE32_ERR_EXPORT_NOT_FOUND;
}

int pe32_export_lookup_ordinal(const uint8_t *buf, uint64_t size,
                               const pe32_info_t *info,
                               const pe32_section_t *secs, uint32_t ordinal,
                               uint32_t *func_rva_out)
{
    if (!buf || !info || !secs || !func_rva_out)
        return PE32_ERR_ARG;
    export_dir_t ed;
    int rc = parse_export_dir(buf, size, info, secs, &ed);
    if (rc != 0)
        return rc;
    if (ordinal < ed.base || ordinal - ed.base >= ed.num_funcs)
        return PE32_ERR_EXPORT_NOT_FOUND;
    return export_func_at(buf, info, secs, &ed, ordinal - ed.base,
                          func_rva_out);
}

const char *pe32_strerror(int err)
{
    switch (err) {
    case 0: return "ok";
    case PE32_ERR_ARG: return "bad argument";
    case PE32_ERR_TRUNC: return "truncated file";
    case PE32_ERR_MZ: return "missing MZ signature";
    case PE32_ERR_LFANEW: return "e_lfanew out of bounds";
    case PE32_ERR_SIG: return "missing PE signature";
    case PE32_ERR_MACHINE: return "not an x86-64 image";
    case PE32_ERR_SECTIONS: return "bad section count";
    case PE32_ERR_OPT_MAGIC: return "not a PE32+ optional header";
    case PE32_ERR_OPT_SIZE: return "bad optional header size";
    case PE32_ERR_IMAGE_SIZE: return "bad SizeOfImage";
    case PE32_ERR_HEADERS: return "bad SizeOfHeaders";
    case PE32_ERR_IMAGE_BASE: return "bad ImageBase";
    case PE32_ERR_ENTRY: return "entry point not in executable data";
    case PE32_ERR_SECTION_VA: return "bad section virtual address";
    case PE32_ERR_SECTION_RAW: return "section raw data out of bounds";
    case PE32_ERR_SECTION_WX: return "writable+executable section";
    case PE32_ERR_SECTION_OVERLAP: return "overlapping sections";
    case PE32_ERR_DIR: return "bad data directory";
    case PE32_ERR_RVA: return "RVA not backed by file data";
    case PE32_ERR_RELOC: return "malformed base relocations";
    case PE32_ERR_RELOC_TYPE: return "unsupported relocation type";
    case PE32_ERR_IMPORT: return "malformed imports";
    case PE32_ERR_IMPORT_NAME: return "bad import name";
    case PE32_ERR_EXPORT: return "malformed exports";
    case PE32_ERR_EXPORT_FORWARDER: return "forwarded export unsupported";
    case PE32_ERR_EXPORT_NOT_FOUND: return "export not found";
    case PE32_ERR_ALIGN: return "bad alignment field";
    default: return "unknown error";
    }
}
