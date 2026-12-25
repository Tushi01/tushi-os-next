/* Host tests for exec/elf64.c: synthetic ELF64 images built by hand
 * plus single-field mutations. Own main; prints
 * "ELF64-HOST PASS=<n> FAIL=<n>" and exits non-zero on any failure.
 *
 * Build (from repo root):
 *   gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *       -Iexec tests/host/test_elf64.c exec/elf64.c -o /tmp/test_elf64
 */
#include <stdio.h>
#include <string.h>
#include "elf64.h"

static int passed, failed;
#define CHECK(name, cond) do { \
    if (cond) { passed++; printf("PASS %s\n", name); } \
    else { failed++; printf("FAIL %s (line %d)\n", name, __LINE__); } \
} while (0)

#define BUFSZ 0x4000
static uint8_t buf[BUFSZ];

static void wr16(uint64_t off, uint16_t v) { memcpy(buf + off, &v, 2); }
static void wr32(uint64_t off, uint32_t v) { memcpy(buf + off, &v, 4); }
static void wr64(uint64_t off, uint64_t v) { memcpy(buf + off, &v, 8); }

/* phdr i field offsets */
#define PH(i) (64 + (uint64_t)(i) * 56)

static void phdr(int i, uint32_t type, uint32_t flags, uint64_t offset,
                 uint64_t vaddr, uint64_t filesz, uint64_t memsz)
{
    wr32(PH(i) + 0, type);
    wr32(PH(i) + 4, flags);
    wr64(PH(i) + 8, offset);
    wr64(PH(i) + 16, vaddr);
    wr64(PH(i) + 24, vaddr); /* p_paddr */
    wr64(PH(i) + 32, filesz);
    wr64(PH(i) + 40, memsz);
    wr64(PH(i) + 48, 0x1000);
}

/* Minimal valid image, 4 phdrs (4th is a spare slot for interp/note):
 *   LOAD R   headers  vaddr=base        offset 0      filesz 0x200
 *   LOAD R+X code     vaddr=base+0x1000 offset 0x1000 filesz 0x100
 *   LOAD R+W data     vaddr=base+0x2000 offset 0x2000 filesz 0x80 memsz 0x100
 *   spare (PT_NULL)
 * Entry = base+0x1000. */
static void build(uint16_t type, uint64_t base)
{
    memset(buf, 0, sizeof(buf));
    buf[0] = 0x7f; buf[1] = 'E'; buf[2] = 'L'; buf[3] = 'F';
    buf[4] = 2; /* ELFCLASS64 */
    buf[5] = 1; /* little-endian */
    buf[6] = 1; /* EV_CURRENT */
    wr16(16, type);
    wr16(18, 62);          /* EM_X86_64 */
    wr32(20, 1);           /* e_version */
    wr64(24, base + 0x1000); /* e_entry */
    wr64(32, 64);          /* e_phoff */
    wr16(52, 64);          /* e_ehsize */
    wr16(54, 56);          /* e_phentsize */
    wr16(56, 4);           /* e_phnum */
    phdr(0, 1, 4, 0x0000, base + 0x0000, 0x200, 0x200);
    phdr(1, 1, 5, 0x1000, base + 0x1000, 0x100, 0x100);
    phdr(2, 1, 6, 0x2000, base + 0x2000, 0x80, 0x100);
    phdr(3, 0, 0, 0, 0, 0, 0); /* PT_NULL spare */
}

static elf64_info_t info;
static elf64_segment_t segs[ELF64_MAX_SEGMENTS];
static int nseg;
static int parse(void) { return elf64_parse(buf, BUFSZ, &info, segs, &nseg); }

int main(void)
{
    /* --- valid ET_EXEC --- */
    build(2, 0x400000);
    CHECK("exec-valid", parse() == 0);
    CHECK("exec-fields", info.type == 2 && info.entry == 0x401000 &&
          info.phnum == 4 && info.phoff == 64 && nseg == 3);
    CHECK("exec-range", info.load_min == 0x400000 &&
          info.load_max == 0x402100);
    CHECK("exec-phdr-vaddr", info.phdr_vaddr == 0x400040);
    CHECK("exec-no-interp-no-note",
          !info.has_interp && !info.has_tushi_note);
    CHECK("exec-seg-flags", segs[0].flags == 4 && segs[1].flags == 5 &&
          segs[2].flags == 6 && segs[2].memsz == 0x100 &&
          segs[2].filesz == 0x80);

    /* --- valid ET_DYN (relative vaddrs) --- */
    build(3, 0);
    CHECK("dyn-valid", parse() == 0 && info.type == 3 &&
          info.entry == 0x1000 && info.load_min == 0 &&
          info.phdr_vaddr == 64);

    /* --- header mutations --- */
    build(2, 0x400000); buf[1] = 'X';
    CHECK("bad-magic", parse() == ELF64_ERR_MAGIC);
    build(2, 0x400000); buf[4] = 1;
    CHECK("bad-class32", parse() == ELF64_ERR_CLASS);
    build(2, 0x400000); buf[5] = 2;
    CHECK("bad-bigendian", parse() == ELF64_ERR_DATA);
    build(2, 0x400000); buf[6] = 0;
    CHECK("bad-ident-version", parse() == ELF64_ERR_VERSION);
    build(2, 0x400000); wr32(20, 2);
    CHECK("bad-e-version", parse() == ELF64_ERR_VERSION);
    build(2, 0x400000); wr16(18, 0x28); /* AArch64 */
    CHECK("bad-machine", parse() == ELF64_ERR_MACHINE);
    build(2, 0x400000); wr16(16, 1); /* ET_REL */
    CHECK("bad-type-rel", parse() == ELF64_ERR_TYPE);
    build(2, 0x400000); wr16(52, 63);
    CHECK("bad-ehsize", parse() == ELF64_ERR_EHSIZE);
    build(2, 0x400000); wr16(54, 55);
    CHECK("bad-phentsize", parse() == ELF64_ERR_EHSIZE);
    build(2, 0x400000); wr16(56, 0);
    CHECK("phnum-zero", parse() == ELF64_ERR_PHDR);
    build(2, 0x400000); wr16(56, 33);
    CHECK("phnum-too-many", parse() == ELF64_ERR_PHDR);
    build(2, 0x400000); wr16(56, 0xffff); /* PN_XNUM */
    CHECK("phnum-pn-xnum", parse() == ELF64_ERR_PHDR);
    build(2, 0x400000); wr64(32, BUFSZ - 100); /* table runs off end */
    CHECK("phoff-out-of-bounds", parse() == ELF64_ERR_PHDR);
    build(2, 0x400000); wr64(32, 0xfffffffffffff000ULL);
    CHECK("phoff-wrap", parse() == ELF64_ERR_PHDR);
    build(2, 0x400000);
    CHECK("truncated", elf64_parse(buf, 32, &info, segs, &nseg) ==
          ELF64_ERR_TRUNC);
    CHECK("null-arg", elf64_parse(NULL, BUFSZ, &info, segs, &nseg) ==
          ELF64_ERR_ARG);

    /* --- segment mutations --- */
    build(2, 0x400000); wr64(PH(2) + 32, 0x200); /* filesz > memsz */
    CHECK("filesz-gt-memsz", parse() == ELF64_ERR_SEGMENT);
    build(2, 0x400000); wr64(PH(1) + 8, BUFSZ - 0x10); /* off+filesz > size */
    wr64(PH(1) + 16, 0x401ff0); /* keep vaddr/offset congruence */
    CHECK("segment-past-eof", parse() == ELF64_ERR_SEGMENT);
    build(2, 0x400000); wr32(PH(1) + 4, 7); /* R+W+X */
    CHECK("w-plus-x", parse() == ELF64_ERR_WX);
    build(2, 0x400000); wr32(PH(1) + 4, 0);
    CHECK("no-perms", parse() == ELF64_ERR_SEGMENT);
    build(2, 0x400000); wr64(PH(2) + 16, 0x401000); /* overlaps code load */
    CHECK("overlap", parse() == ELF64_ERR_OVERLAP);
    build(2, 0x400000); wr64(PH(2) + 16, 0xffffffff80000000ULL);
    CHECK("kernel-vaddr", parse() == ELF64_ERR_RANGE);
    build(2, 0x400000);
    wr64(PH(2) + 16, 0x00007ffffffff000ULL); wr64(PH(2) + 40, 0x2000);
    CHECK("vaddr-crosses-user-limit", parse() == ELF64_ERR_RANGE);
    build(3, 0); wr64(PH(2) + 16, (1ULL << 30)); /* DYN range >= 1 GiB */
    CHECK("dyn-range-too-big", parse() == ELF64_ERR_RANGE);
    build(2, 0x400000); wr64(PH(2) + 40, 33ULL << 20); /* total > 32 MiB */
    CHECK("total-memsz-cap", parse() == ELF64_ERR_TOOBIG);
    build(2, 0x400000); wr64(PH(1) + 48, 0x3000); /* align not pow2 */
    CHECK("align-not-pow2", parse() == ELF64_ERR_SEGMENT);
    build(2, 0x400000); wr64(PH(1) + 16, 0x401100); /* vaddr%align != off%align */
    wr64(24, 0x401100);
    CHECK("align-incongruent", parse() == ELF64_ERR_SEGMENT);

    /* --- entry mutations --- */
    build(2, 0x400000); wr64(24, 0x500000);
    CHECK("entry-outside", parse() == ELF64_ERR_ENTRY);
    build(2, 0x400000); wr64(24, 0x402000); /* in RW data */
    CHECK("entry-not-exec", parse() == ELF64_ERR_ENTRY);
    build(2, 0x400000); wr64(PH(1) + 40, 0x200); wr64(24, 0x401180);
    CHECK("entry-in-bss", parse() == ELF64_ERR_ENTRY);

    /* --- PT_INTERP --- */
    build(3, 0);
    memcpy(buf + 0x3000, "/lib64/ld-linux-x86-64.so.2", 28);
    phdr(3, 3, 4, 0x3000, 0x3000, 28, 28);
    CHECK("interp-present", parse() == 0 && info.has_interp &&
          strcmp(info.interp, "/lib64/ld-linux-x86-64.so.2") == 0);
    build(3, 0);
    memset(buf + 0x3000, 'A', 32); /* no NUL */
    phdr(3, 3, 4, 0x3000, 0x3000, 32, 32);
    CHECK("interp-unterminated", parse() == ELF64_ERR_INTERP);
    build(3, 0);
    phdr(3, 3, 4, BUFSZ - 4, 0x3000, 64, 64); /* past EOF */
    CHECK("interp-past-eof", parse() == ELF64_ERR_INTERP);

    /* --- PT_NOTE: Tushi marker present / absent / malformed --- */
    build(2, 0x400000);
    wr32(0x3000, 6); wr32(0x3004, 0); wr32(0x3008, 1);
    memcpy(buf + 0x300c, "Tushi\0\0\0", 8);
    phdr(3, 4, 4, 0x3000, 0x403000, 20, 20);
    CHECK("tushi-note-present", parse() == 0 && info.has_tushi_note);
    build(2, 0x400000);
    wr32(0x3000, 4); wr32(0x3004, 4); wr32(0x3008, 1);
    memcpy(buf + 0x300c, "GNU\0", 4);
    wr32(0x3010, 0x12345678);
    phdr(3, 4, 4, 0x3000, 0x403000, 20, 20);
    CHECK("other-note-absent", parse() == 0 && !info.has_tushi_note);
    build(2, 0x400000);
    wr32(0x3000, 6); wr32(0x3004, 0); wr32(0x3008, 2); /* wrong type */
    memcpy(buf + 0x300c, "Tushi\0\0\0", 8);
    phdr(3, 4, 4, 0x3000, 0x403000, 20, 20);
    CHECK("tushi-note-wrong-type", parse() == 0 && !info.has_tushi_note);
    build(2, 0x400000);
    wr32(0x3000, 0x1000); wr32(0x3004, 0); wr32(0x3008, 1); /* namesz lies */
    phdr(3, 4, 4, 0x3000, 0x403000, 20, 20);
    CHECK("note-malformed", parse() == ELF64_ERR_NOTE);

    /* --- phdr table not file-backed: phdr_vaddr = 0, still valid --- */
    build(2, 0x400000);
    phdr(0, 1, 4, 0x3000, 0x403000, 0x100, 0x100); /* headers not loaded */
    CHECK("phdr-not-loaded", parse() == 0 && info.phdr_vaddr == 0);

    /* --- more PT_LOAD than the report array holds --- */
    build(2, 0x400000);
    wr16(56, 20);
    {
        int i;
        for (i = 0; i < 20; i++)
            phdr(i, 1, i == 0 ? 5 : 4, 0x1000,
                 0x400000 + (uint64_t)i * 0x10000, 0x10, 0x10);
        wr64(24, 0x400000);
    }
    CHECK("too-many-loads", parse() == ELF64_ERR_TOOMANY);

    /* --- PT_DYNAMIC reported (static-PIE needs relocations) --- */
    build(3, 0);
    phdr(3, 2, 6, 0x2000, 0x2000, 0x80, 0x80);
    CHECK("dynamic-reported", parse() == 0 && info.has_dynamic);

    /* --- segments sharing a page rejected clearly --- */
    build(2, 0x400000);
    phdr(2, 1, 6, 0x1800, 0x401800, 0x80, 0x100);
    CHECK("page-overlap", parse() == ELF64_ERR_OVERLAP);

    /* --- M13 PT_INTERP path policy --- */
    CHECK("interp-path-ld-tushi",
          elf64_interp_path_ok("/lib/ld-tushi.so.1"));
    CHECK("interp-path-ld-musl",
          elf64_interp_path_ok("/lib/ld-musl-x86_64.so.1"));
    CHECK("interp-path-ld-linux",
          elf64_interp_path_ok("/lib64/ld-linux-x86-64.so.2"));
    CHECK("interp-path-relative",
          !elf64_interp_path_ok("lib/ld.so"));
    CHECK("interp-path-root-only", !elf64_interp_path_ok("/"));
    CHECK("interp-path-empty", !elf64_interp_path_ok(""));
    CHECK("interp-path-null", !elf64_interp_path_ok(NULL));
    CHECK("interp-path-dotdot",
          !elf64_interp_path_ok("/lib/../etc/ld.so"));
    CHECK("interp-path-dot",
          !elf64_interp_path_ok("/lib/./ld.so"));
    CHECK("interp-path-double-slash",
          !elf64_interp_path_ok("/lib//ld.so"));
    CHECK("interp-path-trailing-slash",
          !elf64_interp_path_ok("/lib/ld.so/"));
    CHECK("interp-path-space",
          !elf64_interp_path_ok("/lib/ld so"));
    CHECK("interp-path-control",
          !elf64_interp_path_ok("/lib/ld\x01so"));
    CHECK("interp-path-too-long",
          !elf64_interp_path_ok("/lib/aaaaaaaaaaaaaaaaaaaaaaaa"
                                "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
                                "aaaa.so"));

    /* Page-granularity overlap (review M13 M4). */
    CHECK("page-overlap-disjoint-pages",
          !elf64_page_ranges_overlap(0x1000, 0x2000, 0x2000, 0x3000));
    CHECK("page-overlap-shared-page",
          elf64_page_ranges_overlap(0x1800, 0x1900, 0x1f00, 0x2000));
    CHECK("page-overlap-byte-disjoint-same-page",
          elf64_page_ranges_overlap(0x1000, 0x1100, 0x1f00, 0x2000));
    CHECK("page-overlap-adjacent-unaligned",
          elf64_page_ranges_overlap(0x1001, 0x1fff, 0x2000, 0x2001) == 0);
    CHECK("page-overlap-empty",
          !elf64_page_ranges_overlap(0x1000, 0x1000, 0x1000, 0x2000));
    CHECK("page-overlap-loadmin-offset",
          !elf64_page_ranges_overlap(0x30020000ULL, 0x30024000ULL,
                                     0x10000000ULL, 0x10030000ULL));

    printf("ELF64-HOST PASS=%d FAIL=%d\n", passed, failed);
    return failed ? 1 : 0;
}
