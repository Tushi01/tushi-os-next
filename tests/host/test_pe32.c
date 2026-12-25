/* Host tests for the pure PE32+ parser (exec/pe32.c).
 *
 * Builds a synthetic valid PE32+ image in a buffer, then mutates it
 * into hostile variants (broken signatures, overlapping/W+X
 * sections, entry outside executable data, raw data past EOF,
 * unterminated import names, forwarded exports, relocations into
 * BSS, ...) and checks the parser refuses each with the right
 * distinct error.  Run with ASan/UBSan:
 *   gcc -std=c11 -Wall -Wextra -Werror \
 *     -fsanitize=address,undefined -Iexec \
 *     tests/host/test_pe32.c exec/pe32.c -o /tmp/test_pe32
 * Prints PE32-HOST PASS=<n> FAIL=<n>; exit code non-zero on failure.
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "pe32.h"

static int passed, failed;
#define CHECK(name, cond) do { \
    if (cond) { passed++; printf("PASS %s\n", name); } \
    else { failed++; printf("FAIL %s (line %d)\n", name, __LINE__); } \
} while (0)

/* Synthetic image layout:
 *   headers 0x000..0x400 (e_lfanew 0x80, opt 240, 3 sections)
 *   .text  VA 0x1000 vsize 0x180  raw 0x400+0x200  RX
 *   .rdata VA 0x2000 vsize 0x400  raw 0x600+0x400  R
 *   .data  VA 0x3000 vsize 0x2000 raw 0xa00+0x200  RW (BSS tail)
 *   SizeOfImage 0x5000, entry 0x1000, base 0x140000000
 * .rdata holds imports (kernel32.dll: WriteFile + ordinal 42),
 * exports (AlphaFunc + one ordinal-only), one DIR64 reloc. */
#define BUF_SIZE 0xc00
#define OPT_OFF 0x98
#define SEC_OFF(i) (0x188 + (i) * 40)
#define RDATA_OFF(rva) (0x600 + ((rva) - 0x2000))

static void put16(uint8_t *b, size_t off, uint16_t v)
{
    b[off] = (uint8_t)v;
    b[off + 1] = (uint8_t)(v >> 8);
}
static void put32(uint8_t *b, size_t off, uint32_t v)
{
    put16(b, off, (uint16_t)v);
    put16(b, off + 2, (uint16_t)(v >> 16));
}
static void put64(uint8_t *b, size_t off, uint64_t v)
{
    put32(b, off, (uint32_t)v);
    put32(b, off + 4, (uint32_t)(v >> 32));
}
static void putstr(uint8_t *b, size_t off, const char *s)
{
    memcpy(b + off, s, strlen(s) + 1);
}
static void put_section(uint8_t *b, int i, const char *name, uint32_t vsize,
                        uint32_t va, uint32_t raw_size, uint32_t raw_ptr,
                        uint32_t chars)
{
    size_t off = SEC_OFF(i);
    memset(b + off, 0, 40);
    memcpy(b + off, name, strlen(name));
    put32(b, off + 8, vsize);
    put32(b, off + 12, va);
    put32(b, off + 16, raw_size);
    put32(b, off + 20, raw_ptr);
    put32(b, off + 36, chars);
}
static void put_dir(uint8_t *b, int idx, uint32_t rva, uint32_t size)
{
    put32(b, OPT_OFF + 112 + idx * 8, rva);
    put32(b, OPT_OFF + 112 + idx * 8 + 4, size);
}

static void make_pe(uint8_t *b)
{
    memset(b, 0, BUF_SIZE);
    b[0] = 'M';
    b[1] = 'Z';
    put32(b, 0x3c, 0x80); /* e_lfanew */
    memcpy(b + 0x80, "PE\0\0", 4);
    put16(b, 0x84, 0x8664); /* machine */
    put16(b, 0x86, 3);      /* sections */
    put16(b, 0x94, 240);    /* SizeOfOptionalHeader */
    put16(b, 0x96, 0x0022); /* characteristics */
    put16(b, OPT_OFF + 0, 0x20b);
    put32(b, OPT_OFF + 16, 0x1000);            /* entry */
    put64(b, OPT_OFF + 24, 0x140000000ULL);    /* image base */
    put32(b, OPT_OFF + 32, 0x1000);            /* section alignment */
    put32(b, OPT_OFF + 36, 0x200);             /* file alignment */
    put32(b, OPT_OFF + 56, 0x5000);            /* SizeOfImage */
    put32(b, OPT_OFF + 60, 0x400);             /* SizeOfHeaders */
    put16(b, OPT_OFF + 68, 3);                 /* subsystem console */
    put16(b, OPT_OFF + 70, 0x0160);            /* dll characteristics */
    put32(b, OPT_OFF + 108, 16);               /* NumberOfRvaAndSizes */
    put_dir(b, PE32_DIR_EXPORT, 0x2100, 0x80);
    put_dir(b, PE32_DIR_IMPORT, 0x2000, 0xc0);
    put_dir(b, PE32_DIR_RELOC, 0x2200, 12);

    put_section(b, 0, ".text", 0x180, 0x1000, 0x200, 0x400,
                0x60000020u); /* CODE|EXECUTE|READ */
    put_section(b, 1, ".rdata", 0x400, 0x2000, 0x400, 0x600,
                0x40000040u); /* INITIALIZED|READ */
    put_section(b, 2, ".data", 0x2000, 0x3000, 0x200, 0xa00,
                0xc0000040u); /* INITIALIZED|READ|WRITE */

    /* Imports: one descriptor + terminator. */
    put32(b, RDATA_OFF(0x2000), 0x2040); /* ILT */
    put32(b, RDATA_OFF(0x200c), 0x20a0); /* name */
    put32(b, RDATA_OFF(0x2010), 0x2060); /* IAT */
    put64(b, RDATA_OFF(0x2040), 0x2080);
    put64(b, RDATA_OFF(0x2048), 0x800000000000002aULL); /* ordinal 42 */
    put64(b, RDATA_OFF(0x2060), 0x2080);
    put64(b, RDATA_OFF(0x2068), 0x800000000000002aULL);
    put16(b, RDATA_OFF(0x2080), 0); /* hint */
    putstr(b, RDATA_OFF(0x2082), "WriteFile");
    putstr(b, RDATA_OFF(0x20a0), "kernel32.dll");

    /* Exports: AlphaFunc (ordinal 1) + ordinal-only (ordinal 2). */
    put32(b, RDATA_OFF(0x210c), 0x20a0); /* dll name */
    put32(b, RDATA_OFF(0x2110), 1);      /* base */
    put32(b, RDATA_OFF(0x2114), 2);      /* NumberOfFunctions */
    put32(b, RDATA_OFF(0x2118), 1);      /* NumberOfNames */
    put32(b, RDATA_OFF(0x211c), 0x2140); /* AddressOfFunctions */
    put32(b, RDATA_OFF(0x2120), 0x2150); /* AddressOfNames */
    put32(b, RDATA_OFF(0x2124), 0x2158); /* AddressOfNameOrdinals */
    put32(b, RDATA_OFF(0x2140), 0x1010);
    put32(b, RDATA_OFF(0x2144), 0x1020);
    put32(b, RDATA_OFF(0x2150), 0x2160);
    put16(b, RDATA_OFF(0x2158), 0);
    putstr(b, RDATA_OFF(0x2160), "AlphaFunc");

    /* One reloc block: DIR64 at 0x2100 + ABSOLUTE padding. */
    put32(b, RDATA_OFF(0x2200), 0x2000);
    put32(b, RDATA_OFF(0x2204), 12);
    put16(b, RDATA_OFF(0x2208), (10 << 12) | 0x100);
    put16(b, RDATA_OFF(0x220a), 0);
}

/* Parse a mutated copy; returns pe32_parse result. */
static uint8_t g_buf[BUF_SIZE];
static pe32_info_t g_info;
static pe32_section_t g_secs[PE32_MAX_SECTIONS];
static int parse_fresh(void)
{
    make_pe(g_buf);
    return pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs);
}

/* Callback collectors. */
static int g_reloc_count;
static uint32_t g_reloc_rva;
static int reloc_cb(void *ctx, uint32_t rva, int type)
{
    (void)ctx;
    g_reloc_count++;
    g_reloc_rva = rva;
    return type == 10 ? 0 : 99;
}
static int reloc_stop_cb(void *ctx, uint32_t rva, int type)
{
    (void)ctx; (void)rva; (void)type;
    return 7;
}
static int g_dll_count;
static char g_dll_name[64];
static uint32_t g_dll_ilt, g_dll_iat;
static int dll_cb(void *ctx, const pe32_import_dll_t *dll)
{
    (void)ctx;
    g_dll_count++;
    snprintf(g_dll_name, sizeof(g_dll_name), "%s", dll->dll_name);
    g_dll_ilt = dll->ilt_rva;
    g_dll_iat = dll->iat_rva;
    return 0;
}
static int g_thunk_count;
static char g_thunk_name[64];
static uint32_t g_thunk_iat[4];
static uint16_t g_thunk_ordinal;
static int thunk_cb(void *ctx, uint32_t iat_rva, const char *name,
                    uint16_t ordinal, int by_ordinal)
{
    (void)ctx;
    if (g_thunk_count < 4)
        g_thunk_iat[g_thunk_count] = iat_rva;
    g_thunk_count++;
    if (by_ordinal)
        g_thunk_ordinal = ordinal;
    else
        snprintf(g_thunk_name, sizeof(g_thunk_name), "%s", name);
    return 0;
}

int main(void)
{
    /* ---- valid image ---- */
    CHECK("valid parse", parse_fresh() == 0);
    CHECK("valid fields", g_info.image_base == 0x140000000ULL &&
          g_info.image_size == 0x5000 && g_info.entry_rva == 0x1000 &&
          g_info.headers_size == 0x400 && g_info.section_count == 3 &&
          g_info.import_rva == 0x2000 && g_info.export_rva == 0x2100 &&
          g_info.reloc_rva == 0x2200);
    CHECK("valid sections", strcmp(g_secs[0].name, ".text") == 0 &&
          g_secs[0].va == 0x1000 && g_secs[2].vsize == 0x2000 &&
          pe32_section_span(&g_secs[2]) == 0x2000);

    uint32_t off = 0;
    CHECK("rva headers", pe32_rva_to_offset(&g_info, g_secs, 0x10, 16,
          &off) == 0 && off == 0x10);
    CHECK("rva section", pe32_rva_to_offset(&g_info, g_secs, 0x1010, 16,
          &off) == 0 && off == 0x410);
    CHECK("rva bss refused", pe32_rva_to_offset(&g_info, g_secs, 0x3400, 1,
          &off) == PE32_ERR_RVA);
    CHECK("rva crossing raw end", pe32_rva_to_offset(&g_info, g_secs,
          0x23f0, 0x20, &off) == PE32_ERR_RVA);
    CHECK("rva wrap refused", pe32_rva_to_offset(&g_info, g_secs,
          0xfffffff0u, 0x20, &off) == PE32_ERR_RVA);

    g_reloc_count = 0;
    CHECK("reloc foreach", pe32_reloc_foreach(g_buf, BUF_SIZE, &g_info,
          g_secs, reloc_cb, NULL) == 0 && g_reloc_count == 1 &&
          g_reloc_rva == 0x2100);
    CHECK("reloc cb stop propagates", pe32_reloc_foreach(g_buf, BUF_SIZE,
          &g_info, g_secs, reloc_stop_cb, NULL) == 7);

    g_dll_count = 0;
    CHECK("import foreach", pe32_import_foreach(g_buf, BUF_SIZE, &g_info,
          g_secs, dll_cb, NULL) == 0 && g_dll_count == 1 &&
          strcmp(g_dll_name, "kernel32.dll") == 0 &&
          g_dll_ilt == 0x2040 && g_dll_iat == 0x2060);
    pe32_import_dll_t dll = {"kernel32.dll", 0x2040, 0x2060};
    g_thunk_count = 0;
    g_thunk_ordinal = 0;
    CHECK("thunk foreach", pe32_import_thunk_foreach(g_buf, BUF_SIZE,
          &g_info, g_secs, &dll, thunk_cb, NULL) == 0 &&
          g_thunk_count == 2 && strcmp(g_thunk_name, "WriteFile") == 0 &&
          g_thunk_ordinal == 42 && g_thunk_iat[0] == 0x2060 &&
          g_thunk_iat[1] == 0x2068);

    uint32_t func = 0;
    CHECK("export by name", pe32_export_lookup(g_buf, BUF_SIZE, &g_info,
          g_secs, "AlphaFunc", &func) == 0 && func == 0x1010);
    CHECK("export missing", pe32_export_lookup(g_buf, BUF_SIZE, &g_info,
          g_secs, "Nope", &func) == PE32_ERR_EXPORT_NOT_FOUND);
    CHECK("export ordinal 2", pe32_export_lookup_ordinal(g_buf, BUF_SIZE,
          &g_info, g_secs, 2, &func) == 0 && func == 0x1020);
    CHECK("export ordinal out of range",
          pe32_export_lookup_ordinal(g_buf, BUF_SIZE, &g_info, g_secs,
          99, &func) == PE32_ERR_EXPORT_NOT_FOUND);

    /* ---- header mutations ---- */
    CHECK("null arg", pe32_parse(NULL, BUF_SIZE, &g_info, g_secs) ==
          PE32_ERR_ARG);
    make_pe(g_buf);
    CHECK("truncated", pe32_parse(g_buf, 0x20, &g_info, g_secs) ==
          PE32_ERR_TRUNC);
    CHECK("truncated section table",
          pe32_parse(g_buf, 0x1f0, &g_info, g_secs) == PE32_ERR_TRUNC);

    parse_fresh(); g_buf[0] = 'X';
    CHECK("bad MZ", pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs) ==
          PE32_ERR_MZ);
    parse_fresh(); put32(g_buf, 0x3c, 0xfffffff0u);
    CHECK("e_lfanew huge", pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs) ==
          PE32_ERR_LFANEW);
    parse_fresh(); put32(g_buf, 0x3c, 0x10);
    CHECK("e_lfanew inside DOS", pe32_parse(g_buf, BUF_SIZE, &g_info,
          g_secs) == PE32_ERR_LFANEW);
    parse_fresh(); g_buf[0x80] = 'X';
    CHECK("bad PE sig", pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs) ==
          PE32_ERR_SIG);
    parse_fresh(); put16(g_buf, 0x84, 0x14c);
    CHECK("32-bit machine", pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs) ==
          PE32_ERR_MACHINE);
    parse_fresh(); put16(g_buf, 0x86, 0);
    CHECK("zero sections", pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs) ==
          PE32_ERR_SECTIONS);
    parse_fresh(); put16(g_buf, 0x86, 17);
    CHECK("17 sections", pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs) ==
          PE32_ERR_SECTIONS);
    parse_fresh(); put16(g_buf, OPT_OFF, 0x10b);
    CHECK("PE32 magic", pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs) ==
          PE32_ERR_OPT_MAGIC);
    parse_fresh(); put16(g_buf, 0x94, 100);
    CHECK("optional header too small",
          pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs) == PE32_ERR_OPT_SIZE);
    parse_fresh(); put32(g_buf, OPT_OFF + 56, 0x5001);
    CHECK("SizeOfImage unaligned", pe32_parse(g_buf, BUF_SIZE, &g_info,
          g_secs) == PE32_ERR_IMAGE_SIZE);
    parse_fresh(); put32(g_buf, OPT_OFF + 56, 0x2000000);
    CHECK("SizeOfImage too large", pe32_parse(g_buf, BUF_SIZE, &g_info,
          g_secs) == PE32_ERR_IMAGE_SIZE);
    parse_fresh(); put32(g_buf, OPT_OFF + 60, 0x100);
    CHECK("SizeOfHeaders too small", pe32_parse(g_buf, BUF_SIZE, &g_info,
          g_secs) == PE32_ERR_HEADERS);
    parse_fresh(); put64(g_buf, OPT_OFF + 24, 0x140001234ULL);
    CHECK("ImageBase unaligned", pe32_parse(g_buf, BUF_SIZE, &g_info,
          g_secs) == PE32_ERR_IMAGE_BASE);
    parse_fresh(); put32(g_buf, OPT_OFF + 32, 0x1800);
    CHECK("section alignment not pow2",
          pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs) == PE32_ERR_ALIGN);
    parse_fresh(); put_dir(g_buf, PE32_DIR_IMPORT, 0x6000, 0xc0);
    CHECK("import dir outside image",
          pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs) == PE32_ERR_DIR);
    parse_fresh(); put_dir(g_buf, PE32_DIR_IMPORT, 0x2000, 0);
    CHECK("import dir size zero", pe32_parse(g_buf, BUF_SIZE, &g_info,
          g_secs) == PE32_ERR_DIR);

    /* ---- entry / section mutations ---- */
    parse_fresh(); put32(g_buf, OPT_OFF + 16, 0x2000);
    CHECK("entry in rdata", pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs) ==
          PE32_ERR_ENTRY);
    parse_fresh(); put32(g_buf, OPT_OFF + 16, 0);
    CHECK("entry zero", pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs) ==
          PE32_ERR_ENTRY);
    parse_fresh(); put32(g_buf, OPT_OFF + 16, 0x1200);
    CHECK("entry past raw text", pe32_parse(g_buf, BUF_SIZE, &g_info,
          g_secs) == PE32_ERR_ENTRY);
    parse_fresh(); put32(g_buf, SEC_OFF(1) + 12, 0x2100);
    CHECK("section VA unaligned", pe32_parse(g_buf, BUF_SIZE, &g_info,
          g_secs) == PE32_ERR_SECTION_VA);
    parse_fresh(); put32(g_buf, SEC_OFF(1) + 12, 0);
    CHECK("section VA zero", pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs) ==
          PE32_ERR_SECTION_VA);
    parse_fresh(); put32(g_buf, SEC_OFF(0) + 20, 0xb00);
    CHECK("raw past EOF", pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs) ==
          PE32_ERR_SECTION_RAW);
    parse_fresh(); put32(g_buf, SEC_OFF(0) + 36, 0xe0000020u);
    CHECK("W+X section", pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs) ==
          PE32_ERR_SECTION_WX);
    parse_fresh(); put32(g_buf, SEC_OFF(1) + 12, 0x1000);
    CHECK("VA overlap", pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs) ==
          PE32_ERR_SECTION_OVERLAP);
    parse_fresh(); put32(g_buf, SEC_OFF(1) + 20, 0x400);
    CHECK("raw overlap", pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs) ==
          PE32_ERR_SECTION_OVERLAP);
    parse_fresh(); put32(g_buf, SEC_OFF(2) + 8, 0x9000);
    CHECK("section past SizeOfImage",
          pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs) ==
          PE32_ERR_SECTION_VA);

    /* ---- reloc mutations (parse ok, walk must refuse) ---- */
    parse_fresh(); put16(g_buf, RDATA_OFF(0x2208), (3 << 12) | 0x100);
    CHECK("reloc bad type", pe32_reloc_foreach(g_buf, BUF_SIZE, &g_info,
          g_secs, reloc_cb, NULL) == PE32_ERR_RELOC_TYPE);
    parse_fresh(); put32(g_buf, RDATA_OFF(0x2204), 0x100);
    CHECK("reloc block past dir", pe32_reloc_foreach(g_buf, BUF_SIZE,
          &g_info, g_secs, reloc_cb, NULL) == PE32_ERR_RELOC);
    parse_fresh(); put_dir(g_buf, PE32_DIR_RELOC, 0x3400, 12);
    CHECK("reloc in BSS parse", pe32_parse(g_buf, BUF_SIZE, &g_info,
          g_secs) == 0);
    CHECK("reloc in BSS refused", pe32_reloc_foreach(g_buf, BUF_SIZE,
          &g_info, g_secs, reloc_cb, NULL) == PE32_ERR_RVA);
    parse_fresh(); put_dir(g_buf, PE32_DIR_RELOC, 0, 0);
    pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs);
    g_reloc_count = 0;
    CHECK("no reloc dir is ok", pe32_reloc_foreach(g_buf, BUF_SIZE,
          &g_info, g_secs, reloc_cb, NULL) == 0 && g_reloc_count == 0);

    /* ---- import mutations ---- */
    parse_fresh();
    put32(g_buf, RDATA_OFF(0x200c), 0x23f0); /* name near raw end */
    memset(g_buf + RDATA_OFF(0x23f0), 'A', 0x10); /* no NUL */
    CHECK("dll name unterminated", pe32_import_foreach(g_buf, BUF_SIZE,
          &g_info, g_secs, dll_cb, NULL) == PE32_ERR_IMPORT_NAME);
    parse_fresh();
    put64(g_buf, RDATA_OFF(0x2040), 0x23f0); /* hint/name near raw end */
    memset(g_buf + RDATA_OFF(0x23f0), 'A', 0x10);
    CHECK("thunk name unterminated",
          pe32_import_thunk_foreach(g_buf, BUF_SIZE, &g_info, g_secs,
          &dll, thunk_cb, NULL) == PE32_ERR_IMPORT_NAME);
    parse_fresh();
    /* Descriptors run off the end of .rdata with no terminator. */
    for (int i = 0; i < 3; i++) {
        uint32_t base = 0x23c0 + (uint32_t)i * 20;
        if (base + 20 <= 0x2400) {
            put32(g_buf, RDATA_OFF(base), 0x2040);
            put32(g_buf, RDATA_OFF(base + 12), 0x20a0);
            put32(g_buf, RDATA_OFF(base + 16), 0x2060);
        }
    }
    put_dir(g_buf, PE32_DIR_IMPORT, 0x23c0, 0x40);
    pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs);
    CHECK("import descriptors unterminated",
          pe32_import_foreach(g_buf, BUF_SIZE, &g_info, g_secs, dll_cb,
          NULL) < 0);
    parse_fresh(); put_dir(g_buf, PE32_DIR_IMPORT, 0, 0);
    pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs);
    g_dll_count = 0;
    CHECK("no import dir is ok", pe32_import_foreach(g_buf, BUF_SIZE,
          &g_info, g_secs, dll_cb, NULL) == 0 && g_dll_count == 0);

    /* ---- export mutations ---- */
    parse_fresh(); put32(g_buf, RDATA_OFF(0x2140), 0x2110);
    CHECK("export forwarder", pe32_export_lookup(g_buf, BUF_SIZE, &g_info,
          g_secs, "AlphaFunc", &func) == PE32_ERR_EXPORT_FORWARDER);
    parse_fresh(); put32(g_buf, RDATA_OFF(0x2114), 0x100000);
    CHECK("export count absurd", pe32_export_lookup(g_buf, BUF_SIZE,
          &g_info, g_secs, "AlphaFunc", &func) == PE32_ERR_EXPORT);
    parse_fresh(); put_dir(g_buf, PE32_DIR_EXPORT, 0, 0);
    pe32_parse(g_buf, BUF_SIZE, &g_info, g_secs);
    CHECK("no export dir", pe32_export_lookup(g_buf, BUF_SIZE, &g_info,
          g_secs, "AlphaFunc", &func) == PE32_ERR_EXPORT_NOT_FOUND);

    printf("PE32-HOST PASS=%d FAIL=%d\n", passed, failed);
    return failed ? 1 : 0;
}
