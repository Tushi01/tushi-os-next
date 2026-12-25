/* ELF64 parser implementation: pure byte inspection, no libc.
 * All multi-byte fields are read little-endian byte by byte so the
 * code is alignment- and host-endianness-independent. Written from
 * the public ELF specification. */
#include "elf64.h"

#define EHDR_SIZE   64u
#define PHDR_SIZE   56u
#define PHNUM_MAX   32u
#define PN_XNUM     0xffffu
#define EM_X86_64   62u
#define USER_LIMIT  0x0000800000000000ULL /* canonical user space */
#define DYN_RANGE_MAX (1ULL << 30)        /* 1 GiB relative range */
#define TOTAL_MEM_MAX (32ULL << 20)       /* 32 MiB total memsz */

#define PT_LOAD   1u
#define PT_INTERP 3u
#define PT_DYNAMIC 2u
#define PT_NOTE   4u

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

/* [off, off+len) inside [0, size), without wrapping. */
static int range_in_file(uint64_t off, uint64_t len, uint64_t size)
{
    if (off > size)
        return 0;
    if (len > size - off)
        return 0;
    return 1;
}

static int is_pow2(uint64_t v)
{
    return v != 0 && (v & (v - 1)) == 0;
}

/* Scan one PT_NOTE segment for the native marker: name "Tushi"
 * (namesz 6 including NUL), type 1. Returns 1 if found, 0 if not,
 * ELF64_ERR_NOTE if the note stream is malformed. */
static int scan_notes(const uint8_t *buf, uint64_t off, uint64_t filesz)
{
    uint64_t pos = 0;
    int found = 0;

    while (pos < filesz) {
        uint32_t namesz, descsz, type;
        uint64_t name_off, adv;

        if (filesz - pos < 12)
            return ELF64_ERR_NOTE;
        namesz = rd32(buf + off + pos);
        descsz = rd32(buf + off + pos + 4);
        type = rd32(buf + off + pos + 8);
        /* name and desc are each padded up to a 4-byte boundary */
        adv = 12 + (((uint64_t)namesz + 3) & ~3ULL) +
              (((uint64_t)descsz + 3) & ~3ULL);
        if (adv > filesz - pos)
            return ELF64_ERR_NOTE;

        name_off = off + pos + 12;
        if (type == 1 && namesz == 6 &&
            buf[name_off + 0] == 'T' && buf[name_off + 1] == 'u' &&
            buf[name_off + 2] == 's' && buf[name_off + 3] == 'h' &&
            buf[name_off + 4] == 'i' && buf[name_off + 5] == '\0')
            found = 1;
        pos += adv;
    }
    return found;
}

int elf64_parse(const uint8_t *buf, uint64_t size, elf64_info_t *info,
                elf64_segment_t *segs, int *seg_count)
{
    uint64_t entry, phoff, total_mem = 0;
    uint16_t type, phnum;
    int nseg = 0, i, j;

    if (buf == NULL || info == NULL || segs == NULL || seg_count == NULL)
        return ELF64_ERR_ARG;

    for (i = 0; i < (int)sizeof(*info); i++)
        ((uint8_t *)info)[i] = 0;
    *seg_count = 0;

    if (size < EHDR_SIZE)
        return ELF64_ERR_TRUNC;
    if (buf[0] != 0x7f || buf[1] != 'E' || buf[2] != 'L' || buf[3] != 'F')
        return ELF64_ERR_MAGIC;
    if (buf[4] != 2) /* ELFCLASS64 */
        return ELF64_ERR_CLASS;
    if (buf[5] != 1) /* ELFDATA2LSB */
        return ELF64_ERR_DATA;
    if (buf[6] != 1) /* EV_CURRENT */
        return ELF64_ERR_VERSION;

    type = rd16(buf + 16);
    if (type != ELF64_ET_EXEC && type != ELF64_ET_DYN)
        return ELF64_ERR_TYPE;
    if (rd16(buf + 18) != EM_X86_64)
        return ELF64_ERR_MACHINE;
    if (rd32(buf + 20) != 1) /* e_version */
        return ELF64_ERR_VERSION;
    if (rd16(buf + 52) != EHDR_SIZE || rd16(buf + 54) != PHDR_SIZE)
        return ELF64_ERR_EHSIZE;

    entry = rd64(buf + 24);
    phoff = rd64(buf + 32);
    phnum = rd16(buf + 56);
    if (phnum == 0 || phnum == PN_XNUM || phnum > PHNUM_MAX)
        return ELF64_ERR_PHDR;
    if ((phoff & 7u) != 0)
        return ELF64_ERR_PHDR;
    if (!range_in_file(phoff, (uint64_t)phnum * PHDR_SIZE, size))
        return ELF64_ERR_PHDR;

    info->entry = entry;
    info->type = type;
    info->phnum = phnum;
    info->phoff = phoff;

    for (i = 0; i < (int)phnum; i++) {
        const uint8_t *ph = buf + phoff + (uint64_t)i * PHDR_SIZE;
        uint32_t p_type = rd32(ph);
        uint32_t p_flags = rd32(ph + 4);
        uint64_t p_offset = rd64(ph + 8);
        uint64_t p_vaddr = rd64(ph + 16);
        uint64_t p_filesz = rd64(ph + 32);
        uint64_t p_memsz = rd64(ph + 40);
        uint64_t p_align = rd64(ph + 48);

        if (p_type == PT_LOAD) {
            elf64_segment_t *s;

            if (p_memsz == 0) {
                if (p_filesz != 0)
                    return ELF64_ERR_SEGMENT;
                continue; /* empty load: nothing to map */
            }
            if (nseg >= ELF64_MAX_SEGMENTS)
                return ELF64_ERR_TOOMANY;
            if (p_filesz > p_memsz)
                return ELF64_ERR_SEGMENT;
            if (!range_in_file(p_offset, p_filesz, size))
                return ELF64_ERR_SEGMENT;
            if ((p_flags & ~(ELF64_PF_R | ELF64_PF_W | ELF64_PF_X)) != 0 ||
                p_flags == 0)
                return ELF64_ERR_SEGMENT;
            if ((p_flags & ELF64_PF_W) && (p_flags & ELF64_PF_X))
                return ELF64_ERR_WX;
            if (p_align > 1) {
                if (!is_pow2(p_align))
                    return ELF64_ERR_SEGMENT;
                if ((p_vaddr % p_align) != (p_offset % p_align))
                    return ELF64_ERR_SEGMENT;
            }
            /* vaddr range: no wrap, inside canonical user space;
             * ET_DYN ranges are relative and capped at 1 GiB. */
            if (p_memsz > USER_LIMIT || p_vaddr > USER_LIMIT - p_memsz)
                return ELF64_ERR_RANGE;
            if (type == ELF64_ET_DYN && p_vaddr + p_memsz > DYN_RANGE_MAX)
                return ELF64_ERR_RANGE;

            total_mem += p_memsz;
            if (total_mem > TOTAL_MEM_MAX)
                return ELF64_ERR_TOOBIG;

            for (j = 0; j < nseg; j++) {
                uint64_t a0 = segs[j].vaddr, a1 = a0 + segs[j].memsz;
                uint64_t b0 = p_vaddr, b1 = b0 + p_memsz;
                if (b0 < a1 && a0 < b1)
                    return ELF64_ERR_OVERLAP;
                /* Shared-page segments are not merged by the
                 * loader; reject clearly instead of failing
                 * mid-map (M5/M6 review finding 12). */
                if (p_memsz && segs[j].memsz &&
                    (b0 & ~0xfffULL) < ((a1 + 0xfffULL) & ~0xfffULL) &&
                    (a0 & ~0xfffULL) < ((b1 + 0xfffULL) & ~0xfffULL))
                    return ELF64_ERR_OVERLAP;
            }

            s = &segs[nseg++];
            s->vaddr = p_vaddr;
            s->offset = p_offset;
            s->filesz = p_filesz;
            s->memsz = p_memsz;
            s->flags = p_flags;

            if (nseg == 1 || p_vaddr < info->load_min)
                info->load_min = p_vaddr;
            if (p_vaddr + p_memsz > info->load_max)
                info->load_max = p_vaddr + p_memsz;
        } else if (p_type == PT_INTERP) {
            uint64_t k;
            int terminated = 0;

            if (info->has_interp)
                return ELF64_ERR_INTERP;
            if (p_filesz == 0 || p_filesz > sizeof(info->interp))
                return ELF64_ERR_INTERP;
            if (!range_in_file(p_offset, p_filesz, size))
                return ELF64_ERR_INTERP;
            for (k = 0; k < p_filesz; k++) {
                char c = (char)buf[p_offset + k];
                info->interp[k] = c;
                if (c == '\0') {
                    terminated = 1;
                    break;
                }
            }
            if (!terminated)
                return ELF64_ERR_INTERP;
            info->has_interp = 1;
        } else if (p_type == PT_NOTE) {
            int r;

            if (!range_in_file(p_offset, p_filesz, size))
                return ELF64_ERR_NOTE;
            r = scan_notes(buf, p_offset, p_filesz);
            if (r < 0)
                return r;
            if (r == 1)
                info->has_tushi_note = 1;
        } else if (p_type == PT_DYNAMIC) {
            info->has_dynamic = 1;
        }
        /* Other segment types (PT_GNU_STACK, ...) are ignored by
         * the parser; policy is the loader's. */
    }

    if (nseg == 0)
        return ELF64_ERR_SEGMENT;

    /* Entry must land in file-backed bytes of an executable load:
     * not in BSS, not in a data segment, not outside the image. */
    {
        int entry_ok = 0;
        for (j = 0; j < nseg; j++) {
            if ((segs[j].flags & ELF64_PF_X) &&
                entry >= segs[j].vaddr &&
                entry - segs[j].vaddr < segs[j].filesz)
                entry_ok = 1;
        }
        if (!entry_ok)
            return ELF64_ERR_ENTRY;
    }

    /* AT_PHDR support: only if the whole phdr table is file-backed
     * inside a PT_LOAD can its runtime vaddr be derived. */
    info->phdr_vaddr = 0;
    for (j = 0; j < nseg; j++) {
        uint64_t table = (uint64_t)phnum * PHDR_SIZE;
        if (phoff >= segs[j].offset &&
            phoff - segs[j].offset <= segs[j].filesz &&
            table <= segs[j].filesz - (phoff - segs[j].offset))
            info->phdr_vaddr = segs[j].vaddr + (phoff - segs[j].offset);
    }

    *seg_count = nseg;
    return 0;
}

int elf64_interp_path_ok(const char *path)
{
    if (!path || path[0] != '/' || path[1] == '\0')
        return 0;
    uint64_t len = 0;
    while (path[len]) {
        char c = path[len];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '/' || c == '.' ||
                 c == '_' || c == '+' || c == '-';
        if (!ok)
            return 0;
        len++;
        if (len > 63)
            return 0;
    }
    if (path[len - 1] == '/')
        return 0;
    /* Component scan: no empty, "." or ".." components. */
    uint64_t i = 1;
    while (i < len) {
        uint64_t j = i;
        while (j < len && path[j] != '/')
            j++;
        uint64_t clen = j - i;
        if (clen == 0)
            return 0;
        if (clen == 1 && path[i] == '.')
            return 0;
        if (clen == 2 && path[i] == '.' && path[i + 1] == '.')
            return 0;
        i = j + 1;
    }
    return 1;
}

int elf64_page_ranges_overlap(uint64_t a_lo, uint64_t a_hi,
                              uint64_t b_lo, uint64_t b_hi)
{
    if (a_lo >= a_hi || b_lo >= b_hi)
        return 0;
    if (a_hi < a_lo || b_hi < b_lo)
        return 1; /* wrapped range: refuse placement */
    uint64_t a0 = a_lo & ~0xfffULL;
    uint64_t b0 = b_lo & ~0xfffULL;
    uint64_t a1 = (a_hi + 0xfffULL) & ~0xfffULL;
    uint64_t b1 = (b_hi + 0xfffULL) & ~0xfffULL;
    if (a1 < a0 || b1 < b0)
        return 1; /* rounding wrapped */
    return a0 < b1 && b0 < a1;
}
