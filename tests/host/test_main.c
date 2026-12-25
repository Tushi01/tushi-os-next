/* Host unit tests for pure logic shared with bootloader/kernel:
 * ELF64 validation, memory-map accounting, framebuffer drawing.
 * Prints one line per check and a final PASS/FAIL/SKIP summary;
 * exit code is non-zero if anything failed. SKIP is never a PASS. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "elf.h"
#include "memmap.h"
#include "fb.h"

static int passed, failed;
#define CHECK(name, cond) do { \
    if (cond) { passed++; printf("PASS %s\n", name); } \
    else { failed++; printf("FAIL %s (line %d)\n", name, __LINE__); } \
} while (0)

/* Build a synthetic ELF64 image: one PT_LOAD at 0x100000, entry inside. */
static size_t make_elf(uint8_t *buf, size_t cap)
{
    memset(buf, 0, cap);
    elf64_ehdr *eh = (elf64_ehdr *)buf;
    eh->ident[0] = 0x7f; eh->ident[1] = 'E';
    eh->ident[2] = 'L'; eh->ident[3] = 'F';
    eh->ident[4] = 2; eh->ident[5] = 1;
    eh->type = 2; eh->machine = ELF_MACHINE_X86_64; eh->version = 1;
    eh->entry = 0x100100;
    eh->phoff = sizeof(elf64_ehdr);
    eh->ehsize = sizeof(elf64_ehdr);
    eh->phentsize = sizeof(elf64_phdr);
    eh->phnum = 1;
    elf64_phdr *ph = (elf64_phdr *)(buf + eh->phoff);
    ph->type = ELF_PT_LOAD; ph->flags = 5;
    ph->offset = 0x100; ph->vaddr = ph->paddr = 0x100000;
    ph->filesz = 0x200; ph->memsz = 0x400; ph->align = 0x1000;
    return 0x300;
}

static void test_elf(void)
{
    static uint8_t buf[4096];
    uint64_t entry, lo, hi;
    size_t n = make_elf(buf, sizeof(buf));
    CHECK("elf valid accepted",
          elf64_validate(buf, n, &entry, &lo, &hi) == ELF_OK);
    CHECK("elf entry/lo/hi", entry == 0x100100 && lo == 0x100000 &&
          hi == 0x100400);

    uint8_t bad[4096];
    memcpy(bad, buf, sizeof(buf)); bad[1] = 'X';
    CHECK("elf bad magic rejected",
          elf64_validate(bad, n, NULL, NULL, NULL) == ELF_ERR_MAGIC);
    memcpy(bad, buf, sizeof(buf)); bad[4] = 1;
    CHECK("elf 32-bit rejected",
          elf64_validate(bad, n, NULL, NULL, NULL) == ELF_ERR_CLASS);
    memcpy(bad, buf, sizeof(buf));
    ((elf64_ehdr *)bad)->machine = 0x28; /* AArch64 */
    CHECK("elf wrong machine rejected",
          elf64_validate(bad, n, NULL, NULL, NULL) == ELF_ERR_MACHINE);
    CHECK("elf truncated rejected",
          elf64_validate(buf, 20, NULL, NULL, NULL) == ELF_ERR_TOO_SMALL);
    memcpy(bad, buf, sizeof(buf));
    ((elf64_phdr *)(bad + sizeof(elf64_ehdr)))->filesz = 0x99999;
    ((elf64_phdr *)(bad + sizeof(elf64_ehdr)))->memsz = 0x99999;
    CHECK("elf segment past EOF rejected",
          elf64_validate(bad, n, NULL, NULL, NULL) == ELF_ERR_SEGMENT_RANGE);
    memcpy(bad, buf, sizeof(buf));
    ((elf64_ehdr *)bad)->entry = 0x500000;
    CHECK("elf entry outside load rejected",
          elf64_validate(bad, n, NULL, NULL, NULL) == ELF_ERR_BAD_SEGMENT);
    memcpy(bad, buf, sizeof(buf));
    ((elf64_phdr *)(bad + sizeof(elf64_ehdr)))->type = 2; /* PT_DYNAMIC */
    CHECK("elf no PT_LOAD rejected",
          elf64_validate(bad, n, NULL, NULL, NULL) == ELF_ERR_NO_LOAD);
    memcpy(bad, buf, sizeof(buf));
    ((elf64_phdr *)(bad + sizeof(elf64_ehdr)))->flags = 4; /* R, not X */
    CHECK("elf entry in non-exec segment rejected",
          elf64_validate(bad, n, NULL, NULL, NULL) == ELF_ERR_BAD_SEGMENT);
    memcpy(bad, buf, sizeof(buf));
    ((elf64_ehdr *)bad)->entry = 0x100300; /* in BSS (past filesz) */
    CHECK("elf entry in BSS rejected",
          elf64_validate(bad, n, NULL, NULL, NULL) == ELF_ERR_BAD_SEGMENT);
    memcpy(bad, buf, sizeof(buf));
    ((elf64_ehdr *)bad)->type = 1; /* ET_REL */
    CHECK("elf ET_REL rejected",
          elf64_validate(bad, n, NULL, NULL, NULL) == ELF_ERR_BAD_SEGMENT);
    memcpy(bad, buf, sizeof(buf));
    elf64_phdr *lp = (elf64_phdr *)(bad + sizeof(elf64_ehdr));
    lp->paddr = lp->vaddr = 0x80000; /* below 1 MiB */
    ((elf64_ehdr *)bad)->entry = 0x80100;
    CHECK("elf load below 1MiB rejected",
          elf64_validate(bad, n, NULL, NULL, NULL) == ELF_ERR_BAD_SEGMENT);
}

static void test_memmap(void)
{
    tushi_mem_desc descs[4];
    memset(descs, 0, sizeof(descs));
    descs[0].type = TUSHI_MEM_CONVENTIONAL; descs[0].number_of_pages = 25600;
    descs[1].type = TUSHI_MEM_LOADER_CODE;  descs[1].number_of_pages = 16;
    descs[2].type = TUSHI_MEM_MMIO;         descs[2].number_of_pages = 256;
    descs[3].type = TUSHI_MEM_CONVENTIONAL; descs[3].number_of_pages = 1024;
    memmap_stats s = memmap_analyze(descs, sizeof(descs), sizeof(descs[0]));
    CHECK("memmap regions", s.regions == 4);
    CHECK("memmap conventional bytes",
          s.conventional_bytes == (25600ULL + 1024) * 4096);
    CHECK("memmap loader bytes", s.loader_bytes == 16ULL * 4096);
    /* Descriptor stride larger than the struct (future UEFI versions). */
    uint8_t wide[2 * 48];
    memset(wide, 0, sizeof(wide));
    ((tushi_mem_desc *)wide)->type = TUSHI_MEM_CONVENTIONAL;
    ((tushi_mem_desc *)wide)->number_of_pages = 10;
    ((tushi_mem_desc *)(wide + 48))->type = TUSHI_MEM_CONVENTIONAL;
    ((tushi_mem_desc *)(wide + 48))->number_of_pages = 20;
    s = memmap_analyze(wide, sizeof(wide), 48);
    CHECK("memmap wide stride", s.regions == 2 &&
          s.conventional_bytes == 30ULL * 4096);
    s = memmap_analyze(NULL, 0, 40);
    CHECK("memmap empty", s.regions == 0 && s.total_bytes == 0);
}

static void test_fb(void)
{
    static uint32_t pixels[64 * 48];
    framebuffer fb = {pixels, 64, 48, 64, TUSHI_PIXEL_BGRX};
    fb_gradient(&fb, 0x000000, 0xffffff);
    CHECK("fb gradient top dark", (pixels[0] & 0xffffff) == 0);
    CHECK("fb gradient bottom bright",
          (pixels[47 * 64] & 0xffffff) == 0xffffff);
    fb_fill_rect(&fb, 10, 10, 5, 5, 0xff0000); /* red */
    CHECK("fb BGRX red encoding", pixels[10 * 64 + 10] == 0x00ff0000);
    fb.format = TUSHI_PIXEL_RGBX;
    fb_fill_rect(&fb, 20, 10, 5, 5, 0xff0000);
    CHECK("fb RGBX red encoding", pixels[10 * 64 + 20] == 0x000000ff);
    /* Clipping: drawing off-screen must not write out of bounds. */
    fb_fill_rect(&fb, -10, -10, 20, 20, 0x00ff00);
    fb_fill_rect(&fb, 60, 44, 100, 100, 0x00ff00);
    CHECK("fb clipping keeps corner", pixels[0] == fb_encode(&fb, 0x00ff00));
    memset(pixels, 0, sizeof(pixels));
    fb_draw_text(&fb, 0, 0, "TUSHI", 0xffffff, 1);
    int lit = 0;
    for (size_t i = 0; i < 64 * 48; i++) if (pixels[i]) lit++;
    CHECK("fb text draws pixels", lit > 50);
    CHECK("fb text width", fb_text_width("TUSHI", 2) == 5 * 6 * 2);
    CHECK("font lowercase folds", font5x7_find('t') == font5x7_find('T'));
}

int main(void)
{
    test_elf();
    test_memmap();
    test_fb();
    printf("HOST-TESTS PASS=%d FAIL=%d SKIP=0\n", passed, failed);
    return failed ? 1 : 0;
}
