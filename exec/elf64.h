/* ELF64 executable parser (M5/M6): pure, host-testable, no libc.
 *
 * Parses and strictly validates an in-memory ELF64 little-endian
 * x86-64 image (ET_EXEC or ET_DYN) and reports its PT_LOAD segments,
 * entry point, PT_INTERP path and whether it carries the native
 * Tushi note (name "Tushi", type 1) that marks a native Tushi OS
 * NEXT binary as opposed to a foreign (Linux) ELF.
 *
 * The parser only inspects bytes: it never allocates, never copies
 * segment contents and never trusts a field before bounds-checking
 * it against the supplied buffer size. Loading/mapping the segments
 * is the kernel loader's job.
 *
 * Deliberate simplifications (documented, enforced):
 *  - at most ELF64_MAX_SEGMENTS PT_LOAD segments are reported;
 *  - any overlap between the memory ranges of two PT_LOAD segments
 *    is refused, even with identical permissions (our linker
 *    scripts never produce overlapping loads);
 *  - total PT_LOAD memory size is capped at 32 MiB;
 *  - ET_DYN images must fit in a 1 GiB relative range (they are
 *    relocated by the loader to a base it chooses);
 *  - a PT_INTERP path longer than 63 bytes is refused outright
 *    (the loader refuses dynamic images anyway).
 */
#ifndef TUSHI_EXEC_ELF64_H
#define TUSHI_EXEC_ELF64_H

#include <stdint.h>
#include <stddef.h>

#define ELF64_MAX_SEGMENTS 16

/* Segment permission flags (p_flags). */
#define ELF64_PF_X 1u
#define ELF64_PF_W 2u
#define ELF64_PF_R 4u

/* e_type values accepted. */
#define ELF64_ET_EXEC 2u
#define ELF64_ET_DYN  3u

typedef struct {
    uint64_t vaddr;  /* p_vaddr (relative to load base for ET_DYN) */
    uint64_t offset; /* p_offset in the file image */
    uint64_t filesz; /* bytes present in the file */
    uint64_t memsz;  /* bytes in memory (>= filesz; tail is BSS) */
    uint32_t flags;  /* ELF64_PF_R / ELF64_PF_W / ELF64_PF_X */
} elf64_segment_t;

typedef struct {
    uint64_t entry;        /* e_entry (relative for ET_DYN) */
    uint16_t type;         /* ELF64_ET_EXEC or ELF64_ET_DYN */
    uint16_t phnum;        /* e_phnum */
    uint64_t phoff;        /* e_phoff */
    int has_interp;
    int has_dynamic;       /* PT_DYNAMIC: needs relocations */        /* PT_INTERP present: dynamic image */
    char interp[64];       /* PT_INTERP path, NUL-terminated */
    int has_tushi_note;    /* PT_NOTE "Tushi" type 1 present */
    uint64_t load_min;     /* lowest PT_LOAD vaddr (memsz > 0) */
    uint64_t load_max;     /* highest PT_LOAD vaddr + memsz */
    uint64_t phdr_vaddr;   /* vaddr of phdr table, 0 if not in a
                              file-backed PT_LOAD (for AT_PHDR) */
} elf64_info_t;

/* Distinct negative error codes. */
#define ELF64_ERR_ARG      (-1)  /* NULL pointer argument */
#define ELF64_ERR_TRUNC    (-2)  /* buffer smaller than ELF header */
#define ELF64_ERR_MAGIC    (-3)  /* bad magic */
#define ELF64_ERR_CLASS    (-4)  /* not ELFCLASS64 */
#define ELF64_ERR_DATA     (-5)  /* not little-endian */
#define ELF64_ERR_VERSION  (-6)  /* bad e_ident/e_version */
#define ELF64_ERR_MACHINE  (-7)  /* not x86-64 */
#define ELF64_ERR_TYPE     (-8)  /* not ET_EXEC / ET_DYN */
#define ELF64_ERR_EHSIZE   (-9)  /* bad e_ehsize / e_phentsize */
#define ELF64_ERR_PHDR     (-10) /* phoff/phnum out of bounds */
#define ELF64_ERR_SEGMENT  (-11) /* malformed PT_LOAD fields */
#define ELF64_ERR_WX       (-12) /* writable + executable segment */
#define ELF64_ERR_OVERLAP  (-13) /* PT_LOAD memory ranges overlap */
#define ELF64_ERR_RANGE    (-14) /* vaddr range wraps / too high */
#define ELF64_ERR_TOOBIG   (-15) /* total memsz over the cap */
#define ELF64_ERR_ENTRY    (-16) /* entry not in exec file bytes */
#define ELF64_ERR_INTERP   (-17) /* malformed PT_INTERP */
#define ELF64_ERR_NOTE     (-18) /* malformed PT_NOTE */
#define ELF64_ERR_TOOMANY  (-19) /* more than ELF64_MAX_SEGMENTS loads */

/* Parse and validate buf[0..size).
 *
 * On success returns 0, fills *info and segs[0..*seg_count).
 * `segs` must have room for ELF64_MAX_SEGMENTS entries.
 * On failure returns a negative ELF64_ERR_* and the outputs are
 * unspecified (info is zeroed before validation starts).
 *
 * Note: has_interp is reported, not treated as an error here; the
 * loader decides policy (M6: refuse with ENOEXEC, no dynamic
 * linking). Likewise has_tushi_note only classifies the image.
 */
int elf64_parse(const uint8_t *buf, uint64_t size, elf64_info_t *info,
                elf64_segment_t *segs, int *seg_count);

/* PT_INTERP policy (M13): the interpreter path must be absolute,
 * 2..63 bytes, with no empty, "." or ".." components, no trailing
 * slash and only [A-Za-z0-9/._+-] characters. Anything else is a
 * malformed interpreter reference (loader: ENOEXEC), never a path
 * the VFS is asked to resolve creatively. Pure, host-tested. */
int elf64_interp_path_ok(const char *path);

/* Page-granularity range overlap (review M13 M4): mapping rounds
 * [lo,hi) out to whole 4 KiB pages, so ranges that merely share
 * a page collide even when the byte ranges are disjoint. Empty
 * ranges never overlap; a range that wraps overlaps everything.
 * Pure, host-tested; the loader uses it for interp-vs-main and
 * interp-vs-brk placement. */
int elf64_page_ranges_overlap(uint64_t a_lo, uint64_t a_hi,
                              uint64_t b_lo, uint64_t b_hi);

#endif /* TUSHI_EXEC_ELF64_H */
