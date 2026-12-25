/* Tushi OS NEXT: pure PE32+ (x86-64 Windows) parser.
 *
 * Host-testable and kernel-usable: only <stdint.h>/<stddef.h>, no libc
 * calls, no allocation, no globals.  Every read from the image buffer
 * is bounds-checked and overflow-safe; the input is treated as fully
 * hostile.  The kernel loader (M6) uses this to validate an image
 * before mapping it: sections are page-aligned, W+X is refused, the
 * entry point must land in raw-backed executable data.
 *
 * Implemented from the public PE/COFF specification; no third-party
 * code.  Deliberate limits (see compat/windows/README.md): x86-64
 * PE32+ only, at most PE32_MAX_SECTIONS sections, SizeOfImage at most
 * 16 MiB, section alignment a power of two >= 0x1000, no forwarded
 * exports, base relocations DIR64/ABSOLUTE only.
 */
#ifndef TUSHI_EXEC_PE32_H
#define TUSHI_EXEC_PE32_H

#include <stdint.h>
#include <stddef.h>

#define PE32_MAX_SECTIONS 16
#define PE32_MAX_IMAGE_SIZE (16u * 1024u * 1024u)
#define PE32_MACHINE_X86_64 0x8664u
#define PE32_OPT_MAGIC_PE32PLUS 0x20bu

/* Section characteristics (IMAGE_SCN_MEM_*). */
#define PE32_SCN_MEM_EXECUTE 0x20000000u
#define PE32_SCN_MEM_READ    0x40000000u
#define PE32_SCN_MEM_WRITE   0x80000000u

/* Data directory indices we surface. */
#define PE32_DIR_EXPORT 0
#define PE32_DIR_IMPORT 1
#define PE32_DIR_RELOC  5
#define PE32_DIR_TLS    9

/* Distinct negative error codes; 0 is success.  Callbacks passed to
 * the *_foreach functions may return any non-zero value to stop the
 * walk; that value is propagated unchanged. */
#define PE32_ERR_ARG            (-1)  /* NULL pointer / bad argument */
#define PE32_ERR_TRUNC          (-2)  /* buffer too small for a structure */
#define PE32_ERR_MZ             (-3)  /* missing MZ signature */
#define PE32_ERR_LFANEW         (-4)  /* e_lfanew out of bounds */
#define PE32_ERR_SIG            (-5)  /* missing PE\0\0 signature */
#define PE32_ERR_MACHINE        (-6)  /* not x86-64 */
#define PE32_ERR_SECTIONS       (-7)  /* section count outside 1..16 */
#define PE32_ERR_OPT_MAGIC      (-8)  /* optional header not PE32+ */
#define PE32_ERR_OPT_SIZE       (-9)  /* optional header too small/large */
#define PE32_ERR_IMAGE_SIZE     (-10) /* SizeOfImage bad/too large */
#define PE32_ERR_HEADERS        (-11) /* SizeOfHeaders inconsistent */
#define PE32_ERR_IMAGE_BASE     (-12) /* ImageBase unaligned/out of range */
#define PE32_ERR_ENTRY          (-13) /* entry not in executable raw data */
#define PE32_ERR_SECTION_VA     (-14) /* section VA unaligned/zero/outside */
#define PE32_ERR_SECTION_RAW    (-15) /* raw data outside file/incoherent */
#define PE32_ERR_SECTION_WX     (-16) /* writable+executable section */
#define PE32_ERR_SECTION_OVERLAP (-17) /* sections overlap in VA or raw */
#define PE32_ERR_DIR            (-18) /* data directory RVA/size bad */
#define PE32_ERR_RVA            (-19) /* RVA not raw-backed (incl. BSS) */
#define PE32_ERR_RELOC          (-20) /* malformed base-reloc block */
#define PE32_ERR_RELOC_TYPE     (-21) /* reloc type not DIR64/ABSOLUTE */
#define PE32_ERR_IMPORT         (-22) /* malformed import descriptor/thunk */
#define PE32_ERR_IMPORT_NAME    (-23) /* import name unterminated/non-ASCII */
#define PE32_ERR_EXPORT         (-24) /* malformed export directory */
#define PE32_ERR_EXPORT_FORWARDER (-25) /* forwarded export: unsupported */
#define PE32_ERR_EXPORT_NOT_FOUND (-26) /* name/ordinal not exported */
#define PE32_ERR_ALIGN          (-27) /* alignment fields not powers of 2 */

typedef struct {
    char name[9]; /* NUL-terminated copy of the 8-byte section name */
    uint32_t va;       /* VirtualAddress (RVA, page aligned) */
    uint32_t vsize;    /* VirtualSize as stored (may be 0) */
    uint32_t raw_ptr;  /* PointerToRawData (file offset) */
    uint32_t raw_size; /* SizeOfRawData */
    uint32_t chars;    /* Characteristics */
} pe32_section_t;

typedef struct {
    uint64_t image_base;
    uint32_t image_size;   /* SizeOfImage */
    uint32_t entry_rva;    /* AddressOfEntryPoint */
    uint32_t headers_size; /* SizeOfHeaders */
    uint32_t section_count;
    uint32_t import_rva, import_size;
    uint32_t export_rva, export_size;
    uint32_t reloc_rva, reloc_size;
    uint32_t tls_rva;
    uint32_t dll_chars; /* DllCharacteristics */
} pe32_info_t;

/* Validate the whole image header + section table.  secs must have
 * room for PE32_MAX_SECTIONS entries; info->section_count of them are
 * filled on success.  On failure the outputs are unspecified. */
int pe32_parse(const uint8_t *buf, uint64_t size, pe32_info_t *info,
               pe32_section_t *secs /* [PE32_MAX_SECTIONS] */);

/* Translate [rva, rva+len) to a file offset.  Only the headers
 * (rva < headers_size) and the raw data of a section are backed;
 * a range reaching into the BSS tail (raw_size < vsize) fails with
 * PE32_ERR_RVA, as does any wrap.  len may be 0 (position check). */
int pe32_rva_to_offset(const pe32_info_t *info, const pe32_section_t *secs,
                       uint32_t rva, uint32_t len, uint32_t *off_out);

/* Virtual span of a section in bytes before page rounding:
 * max(vsize, raw_size).  Helper for the loader. */
uint32_t pe32_section_span(const pe32_section_t *sec);

/* Walk base relocations.  cb is called once per DIR64 entry with the
 * target RVA and type 10; ABSOLUTE entries are padding and skipped.
 * Any other type is PE32_ERR_RELOC_TYPE.  No reloc directory is a
 * successful no-op (the loader must then require the preferred base). */
int pe32_reloc_foreach(const uint8_t *buf, uint64_t size,
                       const pe32_info_t *info, const pe32_section_t *secs,
                       int (*cb)(void *ctx, uint32_t rva, int type),
                       void *ctx);

typedef struct {
    const char *dll_name; /* points into buf, NUL-terminated, ASCII */
    uint32_t ilt_rva;     /* OriginalFirstThunk (may be 0) */
    uint32_t iat_rva;     /* FirstThunk (never 0 in a valid image) */
} pe32_import_dll_t;

/* Walk import descriptors until the all-zero terminator.  DLL names
 * are validated ASCII and NUL-terminated inside raw data.  No import
 * directory is a successful no-op. */
int pe32_import_foreach(const uint8_t *buf, uint64_t size,
                        const pe32_info_t *info, const pe32_section_t *secs,
                        int (*cb)(void *ctx, const pe32_import_dll_t *dll),
                        void *ctx);

/* Walk one DLL's thunks (ILT if present, else IAT).  For by-name
 * imports name points into buf (validated); for by-ordinal imports
 * by_ordinal is 1, ordinal is set and name is NULL.  iat_rva is the
 * RVA of the IAT slot the loader must patch. */
int pe32_import_thunk_foreach(
    const uint8_t *buf, uint64_t size, const pe32_info_t *info,
    const pe32_section_t *secs, const pe32_import_dll_t *dll,
    int (*cb)(void *ctx, uint32_t iat_rva, const char *name,
              uint16_t ordinal, int by_ordinal),
    void *ctx);

/* Look up an exported function by name / by ordinal (ordinal is the
 * public ordinal, i.e. including the export Base).  On success
 * *func_rva_out is the function RVA inside this image.  Forwarded
 * exports fail with PE32_ERR_EXPORT_FORWARDER; missing names and
 * out-of-range ordinals with PE32_ERR_EXPORT_NOT_FOUND. */
int pe32_export_lookup(const uint8_t *buf, uint64_t size,
                       const pe32_info_t *info, const pe32_section_t *secs,
                       const char *name, uint32_t *func_rva_out);
int pe32_export_lookup_ordinal(const uint8_t *buf, uint64_t size,
                               const pe32_info_t *info,
                               const pe32_section_t *secs, uint32_t ordinal,
                               uint32_t *func_rva_out);

/* Short static string for an error code (for loader diagnostics). */
const char *pe32_strerror(int err);

#endif /* TUSHI_EXEC_PE32_H */
