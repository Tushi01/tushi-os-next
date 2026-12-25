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
#include "pmm.h"
#include "vmm.h"
#include "heap.h"
#include "gdt.h"
#include "idt.h"
#include "tushi/syscall.h"
#include "ipc_ring.h"

/* Link stubs for arch/x86_64/idt.c (dispatch targets + asm stubs are
 * kernel-only; host tests exercise the pure encoding functions). */
void klog_exception(regs_t *r, int fatal) { (void)r; (void)fatal; }
_Noreturn void panic_exception(regs_t *r) { (void)r; abort(); }
void pic_eoi(uint8_t irq) { (void)irq; }
int handle_user_exception(regs_t *r) { (void)r; return 0; }
int pic_is_spurious(uint8_t irq) { (void)irq; return 0; }
int apic_active(void) { return 0; }
int signal_irq_current_pid(void) { return -1; }
void signal_irq_deliver(int pid, void *regs) { (void)pid; (void)regs; }
void apic_eoi(void) { }
#define ISR_STUB(n) void isr##n(void) { }
ISR_STUB(0) ISR_STUB(1) ISR_STUB(2) ISR_STUB(3) ISR_STUB(4) ISR_STUB(5)
ISR_STUB(6) ISR_STUB(7) ISR_STUB(8) ISR_STUB(9) ISR_STUB(10) ISR_STUB(11)
ISR_STUB(12) ISR_STUB(13) ISR_STUB(14) ISR_STUB(15) ISR_STUB(16)
ISR_STUB(17) ISR_STUB(18) ISR_STUB(19) ISR_STUB(20) ISR_STUB(21)
ISR_STUB(22) ISR_STUB(23) ISR_STUB(24) ISR_STUB(25) ISR_STUB(26)
ISR_STUB(27) ISR_STUB(28) ISR_STUB(29) ISR_STUB(30) ISR_STUB(31)
ISR_STUB(32) ISR_STUB(33) ISR_STUB(34) ISR_STUB(35) ISR_STUB(36)
ISR_STUB(37) ISR_STUB(38) ISR_STUB(39) ISR_STUB(40) ISR_STUB(41)
ISR_STUB(42) ISR_STUB(43) ISR_STUB(44) ISR_STUB(45) ISR_STUB(46)
ISR_STUB(47)
ISR_STUB(48) ISR_STUB(49) ISR_STUB(50) ISR_STUB(51) ISR_STUB(52)
ISR_STUB(53) ISR_STUB(54) ISR_STUB(55) ISR_STUB(56) ISR_STUB(57)
ISR_STUB(58) ISR_STUB(59) ISR_STUB(60) ISR_STUB(61) ISR_STUB(62)
ISR_STUB(63) ISR_STUB(64) ISR_STUB(65) ISR_STUB(66) ISR_STUB(255)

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

static void test_elf_higher_half(void)
{
    static uint8_t buf[4096];
    uint64_t entry, entry_phys, lo, hi;
    size_t n = make_elf(buf, sizeof(buf));
    elf64_phdr *ph = (elf64_phdr *)(buf + sizeof(elf64_ehdr));
    ph->vaddr = 0xFFFFFFFF80000000ULL; /* linked higher-half, loaded low */
    ((elf64_ehdr *)buf)->entry = 0xFFFFFFFF80000100ULL;
    CHECK("elf higher-half accepted",
          elf64_validate_ex(buf, n, &entry, &entry_phys, &lo, &hi) == ELF_OK);
    CHECK("elf entry phys translated", entry_phys == 0x100100 &&
          entry == 0xFFFFFFFF80000100ULL && lo == 0x100000);
    ph->vaddr = 0xFFFFFFFF80000800ULL; /* page-offset incongruent */
    ((elf64_ehdr *)buf)->entry = 0xFFFFFFFF80000900ULL;
    CHECK("elf incongruent vaddr rejected",
          elf64_validate_ex(buf, n, NULL, NULL, NULL, NULL) ==
          ELF_ERR_BAD_SEGMENT);
}

static void test_pmm(void)
{
    static uint8_t bitmap[8192];
    pmm_t p;
    uint64_t max_phys = 64ULL * 1024 * 1024;
    CHECK("pmm bitmap size", pmm_bitmap_bytes_needed(max_phys) ==
          2 * (max_phys / 4096 / 8)); /* used + usable bitmaps */
    CHECK("pmm init rejects small bitmap",
          pmm_init(&p, bitmap, 16, max_phys) == -1);
    CHECK("pmm init", pmm_init(&p, bitmap, sizeof(bitmap), max_phys) == 0);
    CHECK("pmm alloc before free fails", pmm_alloc_frame(&p) == 0);
    pmm_free_region(&p, 0, 32ULL * 1024 * 1024);
    pmm_free_region(&p, 16ULL * 1024 * 1024, 32ULL * 1024 * 1024);
    /* Overlap must not double count; frame 0 never freed. */
    CHECK("pmm overlap accounting", p.usable_frames ==
          48ULL * 1024 * 1024 / 4096 - 1 && p.free_frames == p.usable_frames);
    pmm_reserve_region(&p, 0x100000, 0x80000); /* kernel image */
    CHECK("pmm reserve accounting", p.free_frames ==
          p.usable_frames && pmm_is_used(&p, 0x100000) == 1);
    uint64_t f1 = pmm_alloc_frame(&p);
    uint64_t f2 = pmm_alloc_frame(&p);
    CHECK("pmm alloc distinct aligned", f1 && f2 && f1 != f2 &&
          (f1 & 4095) == 0 && f1 != 0);
    CHECK("pmm free", pmm_free_frame(&p, f1) == 0);
    CHECK("pmm double free detected", pmm_free_frame(&p, f1) == -1);
    CHECK("pmm free invalid", pmm_free_frame(&p, f2 + 1) == -2 &&
          pmm_free_frame(&p, 0) == -2 &&
          pmm_free_frame(&p, max_phys) == -2);
    CHECK("pmm invariant", p.usable_frames == p.free_frames + 1);
    CHECK("pmm free reserved frame rejected",
          pmm_free_frame(&p, 0x100000) == -1 &&
          pmm_is_used(&p, 0x100000) == 1);
    /* Exhaustion on a tiny map. */
    pmm_t q;
    CHECK("pmm tiny init", pmm_init(&q, bitmap, sizeof(bitmap),
                                    8 * 4096) == 0);
    pmm_free_region(&q, 4096, 3 * 4096);
    CHECK("pmm tiny allocs", pmm_alloc_frame(&q) == 4096 &&
          pmm_alloc_frame(&q) == 8192 && pmm_alloc_frame(&q) == 12288);
    CHECK("pmm exhaustion", pmm_alloc_frame(&q) == 0 && q.free_frames == 0);
}

static uint8_t fake_phys[16 * 1024 * 1024];
static uint64_t fake_next;
static void *fake_p2v(uint64_t pa, void *ctx)
{
    (void)ctx;
    return fake_phys + pa;
}
static uint64_t fake_alloc(void *ctx)
{
    (void)ctx;
    if (fake_next + 4096 > sizeof(fake_phys)) return 0;
    uint64_t pa = fake_next;
    fake_next += 4096;
    return pa;
}

static void test_vmm(void)
{
    memset(fake_phys, 0xAA, sizeof(fake_phys));
    fake_next = 0x100000;
    vmm_t v;
    uint64_t pml4 = fake_alloc(NULL);
    CHECK("vmm init", vmm_init(&v, pml4, fake_p2v, fake_alloc, NULL) == 0);
    CHECK("vmm canonical", vmm_is_canonical(0xFFFFFFFF80000000ULL) &&
          vmm_is_canonical(0x00007FFFFFFFFFFFULL) &&
          !vmm_is_canonical(0x0000800000000000ULL));
    CHECK("vmm index", vmm_index(0xFFFFFFFF80000000ULL, 4) == 511 &&
          vmm_index(0xFFFFFFFF80000000ULL, 3) == 510 &&
          vmm_index(0xFFFFFFFF80000000ULL, 2) == 0);
    CHECK("vmm pte encode masks phys",
          vmm_pte_encode(0x123456789ULL, VMM_PRESENT | VMM_NX) ==
          (0x123456000ULL | VMM_PRESENT | VMM_NX));
    uint64_t va = 0xFFFFFFFF80000000ULL;
    CHECK("vmm map 4k", vmm_map(&v, va, 0x100000,
          VMM_PRESENT | VMM_WRITE | VMM_NX) == 0);
    CHECK("vmm remap rejected", vmm_map(&v, va, 0x200000,
          VMM_PRESENT) == -3);
    CHECK("vmm unaligned rejected", vmm_map(&v, va + 1, 0x200000,
          VMM_PRESENT) == -2);
    uint64_t pte = 0, pa = 0;
    int level = 0;
    CHECK("vmm walk", vmm_walk(&v, va + 0x123, &pte, &level) == 0 &&
          level == 1 && (pte & VMM_WRITE) && (pte & VMM_NX));
    CHECK("vmm translate offset", vmm_translate(&v, va + 0x123, &pa) == 0 &&
          pa == 0x100123);
    CHECK("vmm walk unmapped", vmm_walk(&v, va + 0x100000, NULL, NULL) != 0);
    uint64_t huge_va = 0xFFFF800000000000ULL;
    CHECK("vmm map 2m", vmm_map_2m(&v, huge_va, 0x200000,
          VMM_PRESENT | VMM_WRITE | VMM_NX) == 0);
    CHECK("vmm walk 2m", vmm_walk(&v, huge_va + 0x1FFFFF, &pte, &level) == 0 &&
          level == 2 && (pte & VMM_HUGE));
    CHECK("vmm translate 2m offset",
          vmm_translate(&v, huge_va + 0x12345, &pa) == 0 &&
          pa == 0x212345);
    /* USER flag must propagate to intermediate entries. */
    uint64_t uva = 0x0000000000400000ULL;
    CHECK("vmm map user", vmm_map(&v, uva, 0x300000,
          VMM_PRESENT | VMM_USER) == 0);
    {
        uint64_t *pml4t = (uint64_t *)fake_p2v(pml4, NULL);
        CHECK("vmm user propagates to PML4",
              (pml4t[vmm_index(uva, 4)] & VMM_USER) != 0);
    }
    /* mprotect (M11 fase 5): RW -> RO -> PROT_NONE -> RW. */
    CHECK("vmm protect ro", vmm_protect(&v, uva,
          VMM_PRESENT | VMM_USER | VMM_NX) == 0 &&
          vmm_walk(&v, uva, &pte, NULL) == 0 && !(pte & VMM_WRITE));
    CHECK("vmm protect none", vmm_protect(&v, uva,
          VMM_USER | VMM_NX) == 0 &&
          vmm_walk(&v, uva, NULL, NULL) != 0 &&
          vmm_walk_leaf(&v, uva, &pte) == 0 &&
          (pte & VMM_USER) && !(pte & VMM_PRESENT));
    CHECK("vmm protect back rw", vmm_protect(&v, uva,
          VMM_PRESENT | VMM_USER | VMM_WRITE | VMM_NX) == 0 &&
          vmm_walk(&v, uva, &pte, NULL) == 0 && (pte & VMM_WRITE));
    CHECK("vmm protect unmapped rejected",
          vmm_protect(&v, uva + 0x100000, VMM_PRESENT) != 0);
    CHECK("vmm walk_leaf unmapped",
          vmm_walk_leaf(&v, uva + 0x100000, NULL) != 0);
    CHECK("vmm map_2m over PT rejected",
          vmm_map_2m(&v, va & ~0x1FFFFFULL, 0x400000, VMM_PRESENT) == -3);
    uint64_t old = 0;
    CHECK("vmm unmap 2m", vmm_unmap(&v, huge_va, &old) == 0 &&
          old == 0x200000 &&
          vmm_walk(&v, huge_va, NULL, NULL) != 0);
    CHECK("vmm unmap", vmm_unmap(&v, va, &old) == 0 && old == 0x100000);
    CHECK("vmm unmapped after unmap",
          vmm_walk(&v, va, NULL, NULL) != 0 &&
          vmm_unmap(&v, va, NULL) != 0);
}

static void test_heap(void)
{
    static uint8_t arena[256 * 1024] __attribute__((aligned(4096)));
    heap_t h;
    CHECK("heap init rejects small", heap_init(&h, arena, 1024) == -1);
    CHECK("heap init", heap_init(&h, arena, sizeof(arena)) == 0);
    CHECK("heap alloc zero", heap_alloc(&h, 0, 16) == NULL);
    CHECK("heap alloc too big", heap_alloc(&h, sizeof(arena), 16) == NULL);
    void *a = heap_alloc(&h, 100, 16);
    void *b = heap_alloc(&h, 100, 256);
    CHECK("heap alignment", a && b && ((uintptr_t)b & 255) == 0);
    CHECK("heap free", heap_free(&h, a) == 0);
    CHECK("heap double free detected", heap_free(&h, a) == -1);
    CHECK("heap free foreign", heap_free(&h, arena + sizeof(arena)) == -1);
    CHECK("heap free b", heap_free(&h, b) == 0);
    /* Deterministic stress with pattern verification. */
    enum { N = 128 };
    static void *ptrs[N];
    static size_t sizes[N];
    uint64_t rng = 0x123456789abcdefULL;
    int ok = 1;
    for (int i = 0; i < N; i++) {
        rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
        sizes[i] = 16 + (rng >> 33) % 1024;
        ptrs[i] = heap_alloc(&h, sizes[i], 16);
        if (!ptrs[i]) ok = 0;
        else memset(ptrs[i], 0x40 + i, sizes[i]);
    }
    for (int i = 0; i < N; i += 3)
        if (heap_free(&h, ptrs[i]) != 0) ok = 0;
    for (int i = 0; i < N; i++) {
        if (i % 3 == 0) continue;
        const uint8_t *p = ptrs[i];
        for (size_t j = 0; j < sizes[i]; j++)
            if (p[j] != (uint8_t)(0x40 + i)) ok = 0;
    }
    CHECK("heap stress patterns intact", ok);
    for (int i = 0; i < N; i++)
        if (i % 3 != 0) heap_free(&h, ptrs[i]);
    CHECK("heap coalesces to full arena",
          heap_largest_free(&h) == sizeof(arena) && h.used_bytes == 0);
}

static void test_descriptors(void)
{
    gdt_entry e;
    gdt_encode(&e, 0, 0xFFFFF, 0x9A, 0xA); /* kernel code, long mode */
    CHECK("gdt encode code", e.access == 0x9A &&
          (e.granularity & 0xF0) == 0xA0 && e.limit_low == 0xFFFF &&
          (e.granularity & 0x0F) == 0x0F && e.base_low == 0);
    gdt_encode(&e, 0x12345678, 0x67, 0x89, 0); /* TSS-like */
    CHECK("gdt encode base split", e.base_low == 0x5678 &&
          e.base_mid == 0x34 && e.base_high == 0x12 && e.limit_low == 0x67);
    idt_gate g;
    idt_encode_gate(&g, 0xFFFFFFFF80001234ULL, 0x08, 1, 0x8E);
    CHECK("idt encode gate", g.offset_low == 0x1234 &&
          g.offset_mid == 0x8000 && g.offset_high == 0xFFFFFFFF &&
          g.selector == 0x08 && g.ist == 1 && g.type_attr == 0x8E &&
          g.reserved == 0);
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

static void test_syscall_range(void)
{
    CHECK("user range normal", tushi_user_range_ok(0x400000, 4096));
    CHECK("user range zero len", tushi_user_range_ok(0, 0));
    CHECK("user range kernel addr rejected",
          !tushi_user_range_ok(0xFFFFFFFF80000000ULL, 16));
    CHECK("user range wrap rejected",
          !tushi_user_range_ok(0x00007FFFFFFFFFF0ULL, 0x100));
    CHECK("user range exact top ok",
          tushi_user_range_ok(TUSHI_USER_LIMIT - 16, 16));
    CHECK("user range past top rejected",
          !tushi_user_range_ok(TUSHI_USER_LIMIT - 16, 17));
    CHECK("user range huge len rejected",
          !tushi_user_range_ok(0x400000, 0xFFFFFFFFFFFFFFFFULL));
}

static void test_ipc_ring(void)
{
    ipc_ring_t r;
    ipc_ring_init(&r);
    tushi_ipc_msg_t m, out;
    memset(&m, 0, sizeof(m));
    CHECK("ipc pop empty", ipc_ring_pop(&r, &out) == -1);
    for (int i = 0; i < IPC_RING_CAP; i++) {
        m.sender = i;
        m.len = 1;
        m.data[0] = (uint8_t)(0xA0 + i);
        CHECK("ipc push", ipc_ring_push(&r, &m) == 0);
    }
    CHECK("ipc push full rejected", ipc_ring_push(&r, &m) == -1);
    for (int i = 0; i < IPC_RING_CAP; i++) {
        CHECK("ipc pop order", ipc_ring_pop(&r, &out) == 0 &&
              out.sender == i && out.data[0] == (uint8_t)(0xA0 + i));
    }
    /* Wrap-around keeps working. */
    for (int round = 0; round < 50; round++) {
        m.sender = round;
        if (ipc_ring_push(&r, &m) != 0 || ipc_ring_pop(&r, &out) != 0 ||
            out.sender != round) {
            CHECK("ipc wrap", 0);
            return;
        }
    }
    CHECK("ipc wrap", 1);
}

int main(void)
{
    test_elf();
    test_elf_higher_half();
    test_memmap();
    test_fb();
    test_pmm();
    test_vmm();
    test_heap();
    test_descriptors();
    test_syscall_range();
    test_ipc_ring();
    printf("HOST-TESTS PASS=%d FAIL=%d SKIP=0\n", passed, failed);
    return failed ? 1 : 0;
}
