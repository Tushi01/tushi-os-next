/* Tushi Kernel — Milestone 2: kernel foundation.
 *
 * Boot sequence (ADR-006):
 *  Phase 1 (identity mapping left by UEFI, executing at the physical
 *  alias of the higher-half-linked kernel, RIP-relative accesses only):
 *  serial + structured log, boot-info validation, copy boot-info and
 *  memory map, PMM from the UEFI map, build kernel page tables
 *  (higher-half kernel W^X, direct map, framebuffer, heap, stacks with
 *  guard pages, temporary identity for the transition).
 *  Phase 2 (own page tables, higher-half): drop identity, GDT/TSS,
 *  IDT + PIC + PIT, self-tests (PMM/VMM W^X/heap/timer/int3), M2
 *  identity screen, deterministic markers, idle halt.
 *
 * FAULT_MODE builds (tests) trigger one induced CPU fault after init
 * so the boot test can assert the exception dump + controlled panic.
 *   1 unmapped read   2 write to .rodata (WP)   3 execute heap (NX)
 *   4 divide by zero  5 write stack guard page
 *   6 read removed identity map
 */
#include <stdint.h>
#include <stddef.h>
#include "tushi/boot_info.h"
#include "memmap.h"
#include "fb.h"
#include "log.h"
#include "serial.h"
#include "hal.h"
#include "gdt.h"
#include "idt.h"
#include "pic.h"
#include "pit.h"
#include "pmm.h"
#include "vmm.h"
#include "heap.h"
#include "kernel.h"
#include "sched.h"
#include "syscall.h"
#include "process.h"
#include "vfs.h"
#include "ps2.h"
#include "display.h"
#include "acpi.h"
#include "apic.h"
#include "smp.h"
#include "random.h"
#include "hwinfo.h"

#ifndef FAULT_MODE
#define FAULT_MODE 0
#endif

/* VA layout in kernel.h (ADR-006). */
#define HEAP_PAGES   256u /* 1 MiB fixed arena */
#define STACK_PAGES  16u
#define STACK_TOP    (STACK_VBASE + 4096 + STACK_PAGES * 4096ULL)
#define IST_PAGES    4u
#define IST_TOP      (IST_VBASE + 4096 + IST_PAGES * 4096ULL)
#define SCRATCH_VA   0xFFFFC00000000000ULL
#define PAGE         4096ULL
#define HUGE         (2ULL * 1024 * 1024)

extern char __text_start[], __text_end[];
extern char __rodata_start[], __rodata_end[];
extern char __data_start[], __bss_end[];

void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = dst;
    while (n--) *d++ = (uint8_t)c;
    return dst;
}
void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    while (n--) *d++ = *s++;
    return dst;
}

framebuffer g_fb;
int g_fb_ok;
uint64_t g_fb_phys;
uint64_t g_fb_size;
uint64_t g_ram_mib_pub;
uint64_t g_acpi_rsdp;

static tushi_boot_info g_boot;
static uint8_t g_memmap_copy[128 * 1024];
pmm_t g_pmm;
vmm_t g_vmm;
heap_t g_heap;
static uint64_t g_max_phys;
static uint64_t g_bitmap_phys;
static uint64_t g_ram_mib;
/* Temporary IST/rsp0 stack for the phase-1 GDT (trampoline-mapped);
 * replaced by the guarded stacks in phase 2. */
static uint8_t g_early_stack[8192] __attribute__((aligned(16)));

static uint64_t align_down(uint64_t v, uint64_t a) { return v & ~(a - 1); }
static uint64_t align_up(uint64_t v, uint64_t a)
{
    return (v + a - 1) & ~(a - 1);
}
static uint64_t kern_va2pa(uint64_t va) { return va - KERNEL_VBASE + KERNEL_PBASE; }

/* Raw deterministic markers for the boot test (exact text, once each). */
static void marker_u64(const char *name, uint64_t v)
{
    char buf[20];
    int i = 0;
    serial_puts(name);
    if (v == 0) serial_putc('0');
    while (v) { buf[i++] = (char)('0' + v % 10); v /= 10; }
    while (i) serial_putc(buf[--i]);
    serial_putc('\n');
}

static int buf_putu(char *buf, int pos, uint64_t v);
static int buf_puts(char *buf, int pos, const char *s);

#define CHECK(cond, msg) do { if (!(cond)) panic(msg); } while (0)

/* --- VMM callbacks. The entry trampoline maps the higher-half VA
 * range during phase 1, so absolute function pointers are callable
 * before and after the page-table switch. */
static void *p2v_identity(uint64_t pa, void *ctx)
{
    (void)ctx;
    return (void *)(uintptr_t)pa;
}
static void *p2v_direct(uint64_t pa, void *ctx)
{
    (void)ctx;
    return (void *)(uintptr_t)(DIRECT_BASE + pa);
}
static uint64_t alloc_frame_cb(void *ctx)
{
    (void)ctx;
    return pmm_alloc_frame(&g_pmm);
}
static void map_range_4k(uint64_t va, uint64_t pa, uint64_t len,
                         uint64_t flags)
{
    for (uint64_t off = 0; off < len; off += PAGE)
        CHECK(vmm_map(&g_vmm, va + off, pa + off, flags) == 0,
              "VMM MAP FAILED");
}

static uint64_t alloc_zeroed_frame(void)
{
    uint64_t pa = pmm_alloc_frame(&g_pmm);
    CHECK(pa != 0, "PMM OUT OF FRAMES");
    memset((void *)(uintptr_t)pa, 0, PAGE); /* identity phase */
    return pa;
}

/* ---------------- phase 1: identity, build page tables ---------------- */

static void pmm_setup(const tushi_boot_info *info)
{
    /* Highest RAM-ish physical address (MMIO/reserved excluded). */
    g_max_phys = 0;
    const uint8_t *p = g_memmap_copy;
    for (uint64_t off = 0; off + info->memmap_desc_size <= info->memmap_size;
         off += info->memmap_desc_size) {
        const tushi_mem_desc *d = (const tushi_mem_desc *)(p + off);
        if (d->type == TUSHI_MEM_MMIO || d->type == TUSHI_MEM_MMIO_PORT ||
            d->type == TUSHI_MEM_RESERVED || d->type == TUSHI_MEM_UNUSABLE)
            continue;
        uint64_t end = d->physical_start + d->number_of_pages * PAGE;
        if (end > g_max_phys) g_max_phys = end;
    }
    if (g_max_phys > 64ULL * 1024 * 1024 * 1024) {
        klog(LOG_WARN, "pmm", "RAM above 64 GiB not managed in M2");
        g_max_phys = 64ULL * 1024 * 1024 * 1024;
    }
    CHECK(g_max_phys >= 32ULL * 1024 * 1024, "TOO LITTLE RAM");

    uint64_t bitmap_bytes = pmm_bitmap_bytes_needed(g_max_phys);
    /* Place the bitmap in a conventional region, preferably above the
     * 16 MiB direct-map window whose kernel pages get restricted. */
    g_bitmap_phys = 0;
    for (int pass = 0; pass < 2 && !g_bitmap_phys; pass++) {
        for (uint64_t off = 0;
             off + info->memmap_desc_size <= info->memmap_size;
             off += info->memmap_desc_size) {
            const tushi_mem_desc *d = (const tushi_mem_desc *)(p + off);
            if (d->type != TUSHI_MEM_CONVENTIONAL) continue;
            uint64_t start = d->physical_start;
            uint64_t end = start + d->number_of_pages * PAGE;
            uint64_t cand = align_up(start, PAGE);
            if (pass == 0 && cand < 16ULL * 1024 * 1024)
                cand = 16ULL * 1024 * 1024;
            if (cand + bitmap_bytes <= end &&
                cand + bitmap_bytes <= g_max_phys &&
                (cand + bitmap_bytes <= info->kernel_base ||
                 cand >= info->kernel_base + info->kernel_size)) {
                g_bitmap_phys = cand;
                break;
            }
        }
    }
    CHECK(g_bitmap_phys != 0, "NO ROOM FOR PMM BITMAP");
    CHECK(pmm_init(&g_pmm, (uint8_t *)(uintptr_t)g_bitmap_phys,
                   bitmap_bytes, g_max_phys) == 0, "PMM INIT FAILED");

    /* Free conventional RAM only. Loader/boot/runtime/ACPI regions stay
     * reserved in M2: UEFI page tables and firmware data live there and
     * reclaiming them safely is deferred (declared limit). */
    for (uint64_t off = 0; off + info->memmap_desc_size <= info->memmap_size;
         off += info->memmap_desc_size) {
        const tushi_mem_desc *d = (const tushi_mem_desc *)(p + off);
        if (d->type == TUSHI_MEM_CONVENTIONAL)
            pmm_free_region(&g_pmm, d->physical_start,
                            d->number_of_pages * PAGE);
    }
    pmm_reserve_region(&g_pmm, 0, 1024 * 1024); /* low 1 MiB + frame 0 */
    pmm_reserve_region(&g_pmm, info->kernel_base, info->kernel_size);
    pmm_reserve_region(&g_pmm, g_bitmap_phys, bitmap_bytes);
    if (info->fb_base)
        pmm_reserve_region(&g_pmm, info->fb_base, info->fb_size);
    klog(LOG_INFO, "pmm", "usable pages=%u free=%u max_phys=%x",
         g_pmm.usable_frames, g_pmm.free_frames, g_max_phys);
}

static void vmm_build(const tushi_boot_info *info)
{
    uint64_t pml4 = alloc_zeroed_frame();
    CHECK(vmm_init(&g_vmm, pml4, p2v_identity, alloc_frame_cb, NULL) == 0,
          "VMM INIT FAILED");

    const uint64_t P = VMM_PRESENT, W = VMM_WRITE, NX = VMM_NX,
                   G = VMM_GLOBAL;
    /* Kernel higher-half, W^X per segment. */
    map_range_4k((uint64_t)__text_start, kern_va2pa((uint64_t)__text_start),
                 (uint64_t)__text_end - (uint64_t)__text_start, P | G);
    map_range_4k((uint64_t)__rodata_start,
                 kern_va2pa((uint64_t)__rodata_start),
                 (uint64_t)__rodata_end - (uint64_t)__rodata_start,
                 P | NX | G);
    map_range_4k((uint64_t)__data_start, kern_va2pa((uint64_t)__data_start),
                 (uint64_t)__bss_end - (uint64_t)__data_start,
                 P | W | NX | G);

    /* Direct map: only memory regions the firmware describes as RAM-ish
     * (conventional/loader/boot/runtime/ACPI). Holes and MMIO stay
     * unmapped so a stray pointer faults instead of poking a device
     * through a write-back alias (review M6). 4 KiB pages below 16 MiB
     * so the kernel-image alias can be made read-only below; 2 MiB
     * pages for aligned interiors above that. */
    {
        const uint8_t *mp = g_memmap_copy;
        for (uint64_t off = 0;
             off + info->memmap_desc_size <= info->memmap_size;
             off += info->memmap_desc_size) {
            const tushi_mem_desc *d = (const tushi_mem_desc *)(mp + off);
            if (d->type == TUSHI_MEM_MMIO ||
                d->type == TUSHI_MEM_MMIO_PORT ||
                d->type == TUSHI_MEM_RESERVED ||
                d->type == TUSHI_MEM_UNUSABLE)
                continue;
            uint64_t base = align_down(d->physical_start, PAGE);
            uint64_t end = align_up(d->physical_start +
                                    d->number_of_pages * PAGE, PAGE);
            if (end > g_max_phys)
                end = align_up(g_max_phys, PAGE);
            for (uint64_t pa = base; pa < end;) {
                if (pa >= 16ULL * 1024 * 1024 && (pa & (HUGE - 1)) == 0 &&
                    pa + HUGE <= end) {
                    int rc = vmm_map_2m(&g_vmm, DIRECT_BASE + pa, pa,
                                        P | W | NX | G);
                    CHECK(rc == 0 || rc == -3, "DIRECT MAP FAILED");
                    pa += HUGE;
                } else {
                    int rc = vmm_map(&g_vmm, DIRECT_BASE + pa, pa,
                                     P | W | NX | G);
                    CHECK(rc == 0 || rc == -3, "DIRECT MAP FAILED");
                    pa += PAGE;
                }
            }
        }
    }
    /* The direct-map alias of the kernel image must not be a writable
     * back door around W^X: make it read-only + NX. */
    uint64_t kpa = info->kernel_base;
    uint64_t kend = align_up(info->kernel_base + info->kernel_size, PAGE);
    for (uint64_t pa = kpa; pa < kend; pa += PAGE) {
        uint64_t old = 0;
        CHECK(vmm_unmap(&g_vmm, DIRECT_BASE + pa, &old) == 0 && old == pa,
              "DIRECT ALIAS UNMAP FAILED");
        CHECK(vmm_map(&g_vmm, DIRECT_BASE + pa, pa, P | NX | G) == 0,
              "DIRECT ALIAS REMAP FAILED");
    }

    /* Framebuffer: 2 MiB pages, PAT write-combining (programmed below). */
    if (g_fb_ok) {
        uint64_t base = align_down(info->fb_base, HUGE);
        uint64_t end = align_up(info->fb_base + info->fb_size, HUGE);
        for (uint64_t pa = base; pa < end; pa += HUGE)
            CHECK(vmm_map_2m(&g_vmm, FB_VBASE + (pa - base), pa,
                             P | W | NX | G | VMM_PAT_PDE) == 0,
                  "FB MAP FAILED");
    }

    /* Heap arena, kernel stack + IST stack (guard page left unmapped). */
    for (uint32_t i = 0; i < HEAP_PAGES; i++)
        CHECK(vmm_map(&g_vmm, HEAP_VBASE + i * PAGE, alloc_zeroed_frame(),
                      P | W | NX | G) == 0, "HEAP MAP FAILED");
    for (uint32_t i = 0; i < STACK_PAGES; i++)
        CHECK(vmm_map(&g_vmm, STACK_VBASE + PAGE + i * PAGE,
                      alloc_zeroed_frame(), P | W | NX | G) == 0,
              "STACK MAP FAILED");
    for (uint32_t i = 0; i < IST_PAGES; i++)
        CHECK(vmm_map(&g_vmm, IST_VBASE + PAGE + i * PAGE,
                      alloc_zeroed_frame(), P | W | NX | G) == 0,
              "IST MAP FAILED");

    /* Temporary identity map for the CR3 transition only; removed in
     * phase 2 before any M2 marker is emitted. */
    for (uint64_t pa = 0; pa < 16ULL * 1024 * 1024; pa += HUGE)
        CHECK(vmm_map_2m(&g_vmm, pa, pa, P | W) == 0,
              "IDENTITY MAP FAILED");
}

/* Phase 1 (firmware tables still active): only NXE, which must be on
 * before our tables (with NX bits) are loaded, or bit 63 is reserved.
 * WP/PGE/PAT wait for phase 2: enabling WP while the phase-1 stack
 * sits in a firmware page that may be read-only would fault with the
 * firmware IDT (review M2). */
static void cpu_enable_nxe(void)
{
    uint32_t eax, ebx, ecx, edx;
    hal_cpuid(0x80000000, 0, &eax, &ebx, &ecx, &edx);
    CHECK(eax >= 0x80000001, "CPUID EXTENDED LEAF MISSING");
    hal_cpuid(0x80000001, 0, &eax, &ebx, &ecx, &edx);
    CHECK(edx & (1u << 20), "CPU HAS NO NX SUPPORT");
    hal_wrmsr(HAL_MSR_EFER, hal_rdmsr(HAL_MSR_EFER) | HAL_EFER_NXE);
}

/* Phase 2 (own tables active): WP, PGE, and a fully known PAT:
 * PA0 WB, PA1 WT, PA2 UC-, PA3 UC, PA4 WC (framebuffer), PA5 WT,
 * PA6 UC-, PA7 UC (Intel default except PA4). */
static void cpu_enable_protections(void)
{
    hal_wrmsr(HAL_MSR_PAT, 0x0007040100070406ULL); /* PA4=WC, rest default */
    /* PAE|PGE|OSFXSR|OSXMMEXCPT: FXSAVE/FXRSTOR + SSE for ring 3,
     * saved/restored per task by the scheduler (M3 review). */
    uint64_t cr4 = hal_read_cr4() | (1ULL << 5) | (1ULL << 7) |
                   (1ULL << 9) | (1ULL << 10);
    /* SMEP/SMAP when CPUID advertises them (track E): ring 0
     * may not execute or touch user pages outside the
     * stac/clac window in copy_user_chunked. QEMU qemu64
     * needs +smap,+smep (scripts/run-qemu.sh); without the
     * feature this stays off and the log says so. */
    cpu_hardening_t hf = cpu_hardening_features();
    if (hf.smep)
        cr4 |= HAL_CR4_SMEP;
    if (hf.smap) {
        cr4 |= HAL_CR4_SMAP;
        g_smap_enabled = 1;
    }
    hal_write_cr4(cr4);
    klog(LOG_INFO, "hardening", "HARDENING smap=%s smep=%s",
         hf.smap ? "on" : "off", hf.smep ? "on" : "off");
    hal_write_cr0((hal_read_cr0() | HAL_CR0_WP | (1ULL << 1)) &
                  ~(1ULL << 2)); /* WP|MP, EM=0 */
    hal_write_cr3(g_vmm.pml4_phys); /* flush stale PAT/TLB state */
}

void kernel_main_high(void); /* phase 2, runs higher-half */

void kernel_main(const tushi_boot_info *info)
{
    serial_init();
    klog(LOG_INFO, "kernel", "Tushi Kernel starting (M2 foundation)");

    if (!info || info->magic != TUSHI_BOOT_MAGIC)
        panic("BAD BOOT INFO MAGIC");
    if (info->version != TUSHI_BOOT_VERSION)
        panic("UNSUPPORTED BOOT INFO VERSION");
    if (info->struct_size < sizeof(tushi_boot_info))
        panic("BOOT INFO TOO SMALL");
    CHECK(info->memmap_addr != 0 && info->memmap_size != 0 &&
          info->memmap_desc_size >= sizeof(tushi_mem_desc) &&
          info->memmap_desc_size <= 4096 &&
          info->memmap_desc_version >= 1, "BAD MEMORY MAP DESCRIPTOR");
    /* Copy everything we need: the originals live in loader memory that
     * is not mapped by our page tables. */
    g_boot = *info;
    CHECK(info->memmap_size <= sizeof(g_memmap_copy), "MEMMAP TOO BIG");
    memcpy(g_memmap_copy, (const void *)(uintptr_t)info->memmap_addr,
           (size_t)info->memmap_size);
    g_boot.memmap_addr = 0; /* use g_memmap_copy from here on */
    klog(LOG_INFO, "kernel", "boot info v%u ok", (uint64_t)info->version);

    /* Own GDT/IDT from the start (trampoline maps the stubs): a fault
     * or NMI before phase 2 must land in our handler with a dump, not
     * in the firmware IDT at an unmapped identity address. rsp0/IST
     * point at a temporary trampoline-mapped stack for now. */
    gdt_init((uint64_t)(uintptr_t)(g_early_stack + sizeof(g_early_stack)),
             (uint64_t)(uintptr_t)(g_early_stack + sizeof(g_early_stack)));
    idt_init();

    memmap_stats st = memmap_analyze(g_memmap_copy, info->memmap_size,
                                     info->memmap_desc_size);
    g_ram_mib = st.conventional_bytes / (1024 * 1024);
    g_ram_mib_pub = g_ram_mib;
    g_acpi_rsdp = info->acpi_rsdp;
    marker_u64("MEM_REGIONS=", st.regions);
    marker_u64("RAM_MIB=", g_ram_mib);
    serial_puts(info->acpi_rsdp ? "RSDP=present\n" : "RSDP=absent\n");

    if (info->fb_base && info->fb_width >= 320 && info->fb_width <= 16384 &&
        info->fb_height >= 200 && info->fb_height <= 16384 &&
        info->fb_stride >= info->fb_width &&
        info->fb_size >= (uint64_t)info->fb_stride * info->fb_height * 4 &&
        info->fb_pixel_format <= TUSHI_PIXEL_BGRX) {
        g_fb.pixels = (volatile uint32_t *)(uintptr_t)info->fb_base;
        g_fb.width = info->fb_width;
        g_fb.height = info->fb_height;
        g_fb.stride = info->fb_stride;
        g_fb.format = info->fb_pixel_format;
        g_fb_phys = info->fb_base;
        g_fb_size = info->fb_size;
        g_fb_ok = 1;
    }
    {
        char fbline[64];
        int pos = buf_puts(fbline, 0, "FB=");
        pos = buf_putu(fbline, pos, info->fb_width);
        pos = buf_puts(fbline, pos, "x");
        pos = buf_putu(fbline, pos, info->fb_height);
        pos = buf_puts(fbline, pos, " STRIDE=");
        pos = buf_putu(fbline, pos, info->fb_stride);
        (void)pos;
        serial_puts(fbline);
        serial_putc('\n');
    }

    pmm_setup(info);
    vmm_build(info);
    cpu_enable_nxe();
    klog(LOG_INFO, "vmm", "page tables built, switching to higher-half");

    /* Load CR3, switch to the guarded kernel stack, jump higher-half.
     * Absolute symbol address = higher-half VA (linked there). */
    register uint64_t r_cr3 __asm__("rax") = g_vmm.pml4_phys;
    register uint64_t r_stack __asm__("rcx") = STACK_TOP - 8;
    register uint64_t r_entry __asm__("rbx") =
        (uint64_t)(uintptr_t)kernel_main_high;
    __asm__ volatile("mov %%rax, %%cr3\n\t"
                     "mov %%rcx, %%rsp\n\t"
                     "and $-16, %%rsp\n\t"
                     "xor %%rbp, %%rbp\n\t"
                     "jmp *%%rbx\n\t"
                     :
                     : "r"(r_cr3), "r"(r_stack), "r"(r_entry)
                     : "memory");
    __builtin_unreachable();
}

/* ---------------- phase 2: higher-half ---------------- */

/* IRQ/preemption-safe allocator wrappers (M3): spinlock + cli on
 * single CPU, so a timer preemption or IRQ can never observe a
 * half-updated heap/PMM/VMM. */
static spinlock_t g_heap_lock, g_pmm_lock, g_vmm_lock;

void *kmalloc(uint64_t size)
{
    uint64_t f = spin_lock_irqsave(&g_heap_lock);
    void *p = heap_alloc(&g_heap, size, 16);
    spin_unlock_irqrestore(&g_heap_lock, f);
    return p;
}
void kfree(void *ptr)
{
    uint64_t f = spin_lock_irqsave(&g_heap_lock);
    int rc = heap_free(&g_heap, ptr);
    spin_unlock_irqrestore(&g_heap_lock, f);
    CHECK(rc == 0, "KFREE INVALID POINTER");
}
uint64_t frame_alloc(void)
{
    uint64_t f = spin_lock_irqsave(&g_pmm_lock);
    uint64_t pa = pmm_alloc_frame(&g_pmm);
    spin_unlock_irqrestore(&g_pmm_lock, f);
    return pa;
}
uint64_t frame_alloc_zero(void)
{
    uint64_t pa = frame_alloc();
    if (pa)
        memset(phys_ptr(pa), 0, PAGE);
    return pa;
}
void frame_free(uint64_t pa)
{
    uint64_t f = spin_lock_irqsave(&g_pmm_lock);
    int rc = pmm_free_frame(&g_pmm, pa);
    spin_unlock_irqrestore(&g_pmm_lock, f);
    CHECK(rc == 0, "FRAME DOUBLE FREE");
}
uint64_t frames_alloc_contiguous(uint32_t n)
{
    uint64_t f = spin_lock_irqsave(&g_pmm_lock);
    uint64_t pa = pmm_alloc_contiguous(&g_pmm, n);
    spin_unlock_irqrestore(&g_pmm_lock, f);
    if (pa)
        memset(phys_ptr(pa), 0, (uint64_t)n * PAGE);
    return pa;
}
uint64_t frames_free_count(void)
{
    return g_pmm.free_frames;
}
void *phys_ptr(uint64_t pa)
{
    return (void *)(uintptr_t)(DIRECT_BASE + pa);
}
uint64_t kernel_pml4_phys(void)
{
    return g_vmm.pml4_phys;
}
int kernel_map(uint64_t va, uint64_t pa, uint64_t flags)
{
    uint64_t f = spin_lock_irqsave(&g_vmm_lock);
    int rc = vmm_map(&g_vmm, va, pa, flags);
    spin_unlock_irqrestore(&g_vmm_lock, f);
    return rc;
}
int kernel_unmap(uint64_t va, uint64_t *old_pa)
{
    uint64_t f = spin_lock_irqsave(&g_vmm_lock);
    int rc = vmm_unmap(&g_vmm, va, old_pa);
    spin_unlock_irqrestore(&g_vmm_lock, f);
    if (rc == 0) {
        /* No stale kernel TLB entry anywhere: local invlpg plus
         * IPI shootdown to online APs (no-op single-CPU). The AP
         * handler takes no locks, so this is safe under cli. */
        hal_invlpg(va);
        smp_tlb_shootdown(va);
    }
    return rc;
}
void *kernel_mmio_map(uint64_t pa, uint64_t size)
{
    static uint64_t next_va = MMIO_VBASE;
    if (size == 0 || pa + size < pa)
        return NULL;
    uint64_t base = align_down(pa, PAGE);
    uint64_t end = align_up(pa + size, PAGE);
    uint64_t len = end - base;
    /* Bump allocation under the VMM lock via kernel_map per page;
     * reserve the VA range first with cli to keep it atomic vs IRQ
     * context callers (drivers init from task context today). */
    uint64_t va;
    uint64_t flags = hal_read_rflags();
    hal_cli();
    va = next_va;
    if (va + len > MMIO_VBASE + MMIO_VSIZE) {
        if (flags & (1ULL << 9))
            hal_sti();
        return NULL;
    }
    next_va = va + len;
    if (flags & (1ULL << 9))
        hal_sti();
    for (uint64_t off = 0; off < len; off += PAGE) {
        int rc = kernel_map(va + off, base + off,
                            VMM_PRESENT | VMM_WRITE | VMM_NX |
                            VMM_CD | VMM_WT);
        if (rc != 0)
            return NULL; /* VA range leaked, never reused: safe */
    }
    return (void *)(uintptr_t)(va + (pa - base));
}
size_t kstrlen(const char *s)
{
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}
int kstrcmp(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

static void selftest_pmm(void)
{
    uint64_t before = g_pmm.free_frames;
    uint64_t f = pmm_alloc_frame(&g_pmm);
    CHECK(f != 0 && pmm_is_used(&g_pmm, f) == 1, "PMM ALLOC FAILED");
    volatile uint64_t *p = (volatile uint64_t *)(uintptr_t)(DIRECT_BASE + f);
    *p = 0x54555348494e5854ULL;
    CHECK(*p == 0x54555348494e5854ULL, "DIRECT MAP RW FAILED");
    CHECK(pmm_free_frame(&g_pmm, f) == 0, "PMM FREE FAILED");
    CHECK(pmm_free_frame(&g_pmm, f) == -1, "PMM DOUBLE FREE NOT DETECTED");
    CHECK(g_pmm.free_frames == before, "PMM ACCOUNTING DRIFT");
    marker_u64("PMM_USABLE_PAGES=", g_pmm.usable_frames);
    marker_u64("PMM_FREE_PAGES=", g_pmm.free_frames);
    serial_puts("PMM-OK\n");
}

static void check_pte(uint64_t va, uint64_t must_set, uint64_t must_clear,
                      const char *what)
{
    uint64_t pte = 0;
    int level = 0;
    if (vmm_walk(&g_vmm, va, &pte, &level) != 0)
        panic(what);
    if ((pte & must_set) != must_set || (pte & must_clear) != 0)
        panic(what);
}

static void selftest_vmm(void)
{
    const uint64_t P = VMM_PRESENT, W = VMM_WRITE, NX = VMM_NX;
    check_pte((uint64_t)__text_start, P, W | NX, "TEXT NOT RX");
    check_pte((uint64_t)__rodata_start, P | NX, W, "RODATA NOT R+NX");
    check_pte((uint64_t)__data_start, P | W | NX, 0, "DATA NOT RW+NX");
    check_pte(HEAP_VBASE, P | W | NX, 0, "HEAP NOT RW+NX");
    check_pte(STACK_TOP - PAGE, P | W | NX, 0, "STACK NOT RW+NX");
    /* Guard pages and the removed identity map must be unmapped. */
    CHECK(vmm_walk(&g_vmm, STACK_VBASE, NULL, NULL) != 0,
          "STACK GUARD PAGE MAPPED");
    CHECK(vmm_walk(&g_vmm, IST_VBASE, NULL, NULL) != 0,
          "IST GUARD PAGE MAPPED");
    CHECK(vmm_walk(&g_vmm, KERNEL_PBASE, NULL, NULL) != 0,
          "IDENTITY MAP STILL PRESENT");
    /* Direct-map alias of kernel text: read-only, no exec back door. */
    check_pte(DIRECT_BASE + kern_va2pa((uint64_t)__text_start), P | NX, W,
              "DIRECT KERNEL ALIAS WRITABLE");
    CHECK(hal_rdmsr(HAL_MSR_EFER) & HAL_EFER_NXE, "NXE NOT ACTIVE");
    CHECK(hal_read_cr0() & HAL_CR0_WP, "CR0.WP NOT ACTIVE");
    /* Map / write / unmap / invlpg round-trip on a scratch VA. */
    uint64_t f = pmm_alloc_frame(&g_pmm);
    CHECK(f != 0, "SCRATCH FRAME ALLOC FAILED");
    CHECK(vmm_map(&g_vmm, SCRATCH_VA, f, P | W | NX) == 0,
          "SCRATCH MAP FAILED");
    volatile uint64_t *sp = (volatile uint64_t *)(uintptr_t)SCRATCH_VA;
    *sp = 0x1234567890abcdefULL;
    CHECK(*sp == 0x1234567890abcdefULL, "SCRATCH RW FAILED");
    uint64_t old = 0;
    CHECK(vmm_unmap(&g_vmm, SCRATCH_VA, &old) == 0 && old == f,
          "SCRATCH UNMAP FAILED");
    hal_invlpg(SCRATCH_VA);
    CHECK(vmm_walk(&g_vmm, SCRATCH_VA, NULL, NULL) != 0,
          "SCRATCH STILL MAPPED AFTER UNMAP");
    CHECK(pmm_free_frame(&g_pmm, f) == 0, "SCRATCH FRAME FREE FAILED");
    serial_puts("VMM-OK\n");
}

static void selftest_heap(void)
{
    CHECK(heap_init(&g_heap, (void *)(uintptr_t)HEAP_VBASE,
                    HEAP_PAGES * PAGE) == 0, "HEAP INIT FAILED");
    enum { N = 64 };
    static void *ptrs[N];
    static uint64_t sizes[N];
    uint64_t rng = 0x9e3779b97f4a7c15ULL;
    for (int i = 0; i < N; i++) {
        rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
        sizes[i] = 16 + (rng >> 33) % 2048;
        ptrs[i] = kmalloc(sizes[i]);
        CHECK(ptrs[i] != NULL, "HEAP ALLOC FAILED");
        CHECK(((uintptr_t)ptrs[i] & 15) == 0, "HEAP ALIGNMENT FAILED");
        memset(ptrs[i], 0xA0 + i, (size_t)sizes[i]);
    }
    for (int i = 0; i < N; i += 2) kfree(ptrs[i]);
    for (int i = 1; i < N; i += 2) {
        const uint8_t *b = ptrs[i];
        for (uint64_t j = 0; j < sizes[i]; j++)
            CHECK(b[j] == (uint8_t)(0xA0 + i), "HEAP PATTERN CORRUPT");
    }
    void *big = heap_alloc(&g_heap, 128 * 1024, 4096);
    CHECK(big != NULL && ((uintptr_t)big & 4095) == 0,
          "HEAP BIG/ALIGNED ALLOC FAILED");
    kfree(big);
    for (int i = 1; i < N; i += 2) kfree(ptrs[i]);
    CHECK(heap_free(&g_heap, ptrs[1]) == -1,
          "HEAP DOUBLE FREE NOT DETECTED");
    klog(LOG_INFO, "heap", "used=%u free=%u largest=%u allocs=%u frees=%u",
         g_heap.used_bytes, heap_free_bytes(&g_heap),
         heap_largest_free(&g_heap), g_heap.alloc_count, g_heap.free_count);
    serial_puts("HEAP-OK\n");
}

static void selftest_timer(void)
{
    uint64_t t0 = pit_ticks();
    uint64_t target = t0 + 30; /* 300 ms at 100 Hz */
    uint64_t guard = 0;
    while (pit_ticks() < target) {
        hal_hlt(); /* woken by IRQ0 */
        CHECK(++guard < 1000000, "TIMER NOT TICKING");
    }
    uint64_t elapsed = pit_ticks() - t0;
    CHECK(elapsed >= 30 && elapsed < 200, "TIMER TICK COUNT IMPLAUSIBLE");
    marker_u64("TIMER_TICKS=", elapsed);
    serial_puts("TIMER-OK\n");
}

#if FAULT_MODE != 0
#if FAULT_MODE == 2
static const char ro_probe[] = "TUSHI-RODATA-PROBE";
#endif
static void trigger_fault(void)
{
    serial_puts("FAULT-ARMED\n");
#if FAULT_MODE == 1
    volatile uint64_t *p = (volatile uint64_t *)0x0000400000000000ULL;
    (void)*p;
#elif FAULT_MODE == 2
    volatile char *p = (volatile char *)(uintptr_t)ro_probe;
    *p = 'X';
#elif FAULT_MODE == 3
    uint8_t *code = kmalloc(64);
    CHECK(code != NULL, "FAULT NX ALLOC FAILED");
    code[0] = 0xc3; /* ret */
    ((void (*)(void))(uintptr_t)code)();
#elif FAULT_MODE == 4
    __asm__ volatile("xor %%edx, %%edx\n\t"
                     "mov $1, %%eax\n\t"
                     "xor %%ecx, %%ecx\n\t"
                     "div %%ecx\n\t" ::: "eax", "ecx", "edx");
#elif FAULT_MODE == 5
    volatile uint64_t *p = (volatile uint64_t *)(uintptr_t)STACK_VBASE;
    *p = 1;
#elif FAULT_MODE == 6
    volatile uint64_t *p = (volatile uint64_t *)(uintptr_t)KERNEL_PBASE;
    (void)*p;
#endif
    panic("INDUCED FAULT DID NOT FAULT");
}
#endif

static int buf_putu(char *buf, int pos, uint64_t v)
{
    char tmp[20];
    int i = 0;
    if (v == 0) tmp[i++] = '0';
    while (v) { tmp[i++] = (char)('0' + v % 10); v /= 10; }
    while (i) buf[pos++] = tmp[--i];
    buf[pos] = '\0';
    return pos;
}
static int buf_puts(char *buf, int pos, const char *s)
{
    while (*s) buf[pos++] = *s++;
    buf[pos] = '\0';
    return pos;
}

static void draw_screen(int level)
{
    if (!g_fb_ok) {
        klog(LOG_WARN, "fb", "no usable framebuffer");
        return;
    }
    fb_gradient(&g_fb, 0x0b1e4b, 0x0a7c86);
    int32_t w = (int32_t)g_fb.width, h = (int32_t)g_fb.height;
    int32_t pw = w * 3 / 4, ph = h / 2;
    int32_t px = (w - pw) / 2, py = (h - ph) / 2;
    fb_fill_rect(&g_fb, px, py, pw, ph, 0x10233f);
    fb_fill_rect(&g_fb, px, py, pw, 4, 0x37e0c8);
    fb_fill_rect(&g_fb, px, py + ph - 4, pw, 4, 0x37e0c8);

    const char *title = "TUSHI OS NEXT";
    int32_t scale = w >= 900 ? 8 : 5;
    int32_t tw = fb_text_width(title, scale);
    fb_draw_text(&g_fb, (w - tw) / 2, py + 40, title, 0xffffff, scale);

    const char *sub = level >= 9 ? "HARDWARE + NETWORK - MILESTONE 9"
                      : level >= 6 ? "LINUX + WINDOWS APPS - MILESTONE 6"
                      : level >= 5 ? "USERSPACE + SHELL - MILESTONE 5"
                      : vfs_mounted() ? "STORAGE + TUSHIFS - MILESTONE 4"
                                      : "MULTITASKING - MILESTONE 3";
    int32_t sw = fb_text_width(sub, 3);
    fb_draw_text(&g_fb, (w - sw) / 2, py + 40 + 7 * scale + 24, sub,
                 0x9fe8dc, 3);

    char line[96];
    int pos = 0;
    pos = buf_puts(line, pos, "RAM ");
    pos = buf_putu(line, pos, g_ram_mib);
    pos = buf_puts(line, pos, " MIB  FREE ");
    pos = buf_putu(line, pos, g_pmm.free_frames * PAGE / (1024 * 1024));
    pos = buf_puts(line, pos, " MIB  TASKS ");
    pos = buf_putu(line, pos, (uint64_t)task_count_active());
    pos = buf_puts(line, pos, "  SYSCALLS ");
    pos = buf_putu(line, pos, sched_total_syscalls());
    pos = buf_puts(line, pos, "  TICKS ");
    pos = buf_putu(line, pos, pit_ticks());
    int32_t lw = fb_text_width(line, 2);
    fb_draw_text(&g_fb, (w - lw) / 2, py + ph - 56, line, 0xd7e6f5, 2);
    klog(LOG_INFO, "fb", "identity screen drawn");
}

void kernel_main_high(void)
{
    /* Point VMM callbacks and PMM bitmap at higher-half VAs. */
    g_vmm.phys_to_virt = p2v_direct;
    g_vmm.alloc_frame = alloc_frame_cb;
    g_pmm.bitmap = (uint8_t *)(uintptr_t)(DIRECT_BASE + g_bitmap_phys);
    g_pmm.usable_bitmap = g_pmm.bitmap +
                          pmm_bitmap_bytes_needed(g_max_phys) / 2;
    if (g_fb_ok)
        g_fb.pixels = (volatile uint32_t *)(uintptr_t)(
            FB_VBASE + (g_boot.fb_base & (HUGE - 1)));

    cpu_enable_protections();

    /* Drop the temporary identity map. Reloading CR3 does not flush
     * global TLB entries, so invlpg each identity VA explicitly
     * (review M1; proven by FAULT_MODE 6). */
    uint64_t *pml4 = (uint64_t *)(uintptr_t)(DIRECT_BASE + g_vmm.pml4_phys);
    pml4[0] = 0;
    hal_write_cr3(g_vmm.pml4_phys);
    for (uint64_t va = 0; va < 16ULL * 1024 * 1024; va += HUGE)
        hal_invlpg(va);
    klog(LOG_INFO, "vmm", "higher-half active, identity map removed");

    /* GDT/IDT were loaded in phase 1; now point rsp0/IST1 at the
     * guarded stacks. */
    gdt_set_rsp0(STACK_TOP);
    gdt_set_ist1(IST_TOP);
    uint16_t cs;
    __asm__ volatile("mov %%cs, %0" : "=r"(cs));
    CHECK(cs == GDT_KERNEL_CS, "GDT CS RELOAD FAILED");
    serial_puts("GDT-OK\n");

    pic_remap();
    pit_init(100);
    /* Entropy before any process exists: AT_RANDOM, ASLR and
     * getrandom all draw from this DRBG (track E). */
    random_init();
    hal_sti();
    __asm__ volatile("int3"); /* resumable #BP self-test */
    serial_puts("IDT-OK\n");

    selftest_pmm();
    selftest_vmm();
    selftest_heap();
    selftest_timer();

    /* ACPI + APIC (M11 fase 4): parse MADT, then try to switch
     * interrupts from PIC+PIT to LAPIC+IOAPIC with the LAPIC timer
     * as tick source. Fallback to PIC+PIT is declared, with the
     * reason, and is a supported configuration (\NOAPIC forces it
     * for test/recovery). */
    {
        const acpi_info_t *ai = NULL;
        if (g_acpi_rsdp && acpi_init(g_acpi_rsdp) == 0) {
            ai = acpi_info();
            marker_u64("ACPI_CPUS=", ai ? ai->cpu_count : 0);
            serial_puts("ACPI-OK\n");
        } else {
            serial_puts("M9-SKIP-ACPI\n");
        }
        if (apic_init_bsp(ai,
                          (g_boot.boot_flags &
                           TUSHI_BOOT_FLAG_NOAPIC) != 0)) {
            char line[96];
            int pos = buf_puts(line, 0, "APIC-OK lapic_id=");
            pos = buf_putu(line, pos, apic_bsp_id());
            pos = buf_puts(line, pos, " ioapic=");
            pos = buf_putu(line, pos, apic_ioapic_count());
            pos = buf_puts(line, pos, " timer_counts=");
            pos = buf_putu(line, pos, apic_timer_counts());
            (void)pos;
            serial_puts(line);
            serial_putc('\n');
        } else {
            serial_puts("APIC-FALLBACK reason=");
            serial_puts(apic_fallback_reason());
            serial_puts(" pic-pit\n");
        }

        /* SMP bring-up (APs: kernel idle/work only, processes stay
         * on the BSP — smp.h). Proof, not claim: per-CPU LAPIC
         * timer counters must advance, every AP must answer an
         * IPI ping and execute a verified work-queue job. */
        int cpus = smp_init(ai);
        if (cpus > 1) {
            uint64_t ticks_before = 0, ticks_after = 0;
            for (int i = 1; i < SMP_MAX_CPUS; i++) {
                const percpu_t *pc = smp_percpu(i);
                if (pc && pc->online)
                    ticks_before += pc->timer_ticks;
            }
            uint64_t deadline = pit_ticks() + 30;
            while (pit_ticks() < deadline)
                hal_hlt();
            uint64_t jobs = 0;
            for (int i = 1; i < SMP_MAX_CPUS; i++) {
                const percpu_t *pc = smp_percpu(i);
                if (pc && pc->online)
                    ticks_after += pc->timer_ticks;
            }
            int ping_ok = smp_ipi_ping_test();
            int work_ok = smp_work_test();
            for (int i = 1; i < SMP_MAX_CPUS; i++) {
                const percpu_t *pc = smp_percpu(i);
                if (pc && pc->online)
                    jobs += pc->jobs_done;
            }
            if (ticks_after > ticks_before && ping_ok && work_ok) {
                char line[128];
                int pos = buf_puts(line, 0, "SMP-OK cpus=");
                pos = buf_putu(line, pos, (uint64_t)cpus);
                pos = buf_puts(line, pos, " ap_timer_ticks=");
                pos = buf_putu(line, pos, ticks_after);
                pos = buf_puts(line, pos, " ipi=ok jobs=");
                pos = buf_putu(line, pos, jobs);
                (void)pos;
                serial_puts(line);
                serial_putc('\n');
            } else {
                serial_puts("SMP-FAIL proof-incomplete\n");
            }
        } else {
            serial_puts("SMP-SKIP reason=");
            serial_puts(smp_skip_reason());
            serial_puts(" cpus=1\n");
        }

        /* Hardware report marker: real CPU/RAM/PCI inventory
         * (full detail via shell `hwinfo`). */
        {
            static tushi_hwinfo_t hw;
            hwinfo_fill(&hw);
            char line[160];
            int pos = buf_puts(line, 0, "HWREPORT cpu=");
            pos = buf_puts(line, pos, hw.cpu_vendor);
            pos = buf_puts(line, pos, " cpus=");
            pos = buf_putu(line, pos, hw.cpus_online);
            pos = buf_puts(line, pos, "/");
            pos = buf_putu(line, pos, hw.cpus_present);
            pos = buf_puts(line, pos, " ram_mib=");
            pos = buf_putu(line, pos, hw.ram_mib);
            pos = buf_puts(line, pos, " pci=");
            pos = buf_putu(line, pos, hw.pci_total);
            pos = buf_puts(line, pos,
                           hw.apic_mode ? " irq=apic" : " irq=pic-pit");
            (void)pos;
            serial_puts(line);
            serial_putc('\n');
            serial_puts("HWREPORT-OK\n");
        }
    }

#if FAULT_MODE != 0
    trigger_fault();
#endif
    serial_puts("TUSHI-NEXT-M2-OK\n");

    /* M3: scheduler + syscalls + multitasking self-tests. The
     * current context becomes the init task; PIT ticks now drive
     * preemption through sched_tick. */
    sched_init(STACK_TOP);
    syscall_init(STACK_TOP);
    display_init();
    ps2_init(g_fb_ok ? g_fb.width : 1280, g_fb_ok ? g_fb.height : 800);
    pit_set_tick_callback(sched_tick);
    int level = 3;
    {
        extern void m3_selftest(void);
        extern int m4_storage_init(void);
        extern void m4_selftest(void);
        extern int m5_selftest(void);
        extern int m6_selftest(int);
        extern int m9_selftest(int, int);
        /* Storage init is production code and always runs. The
         * M3-M6/M9 self-tests are destructive/test-only and run
         * ONLY behind the live/test gate (M11 F4): \SELFTEST on
         * the ESP (boot_flags) or /etc/selftest on the root fs.
         * Installed systems carry neither. */
        m4_storage_init();
        tushi_stat_t gst;
        int gate = (g_boot.boot_flags & TUSHI_BOOT_FLAG_SELFTEST) != 0 ||
                   (vfs_mounted() &&
                    vfs_stat_kernel("/etc/selftest", &gst) == 0);
        if (gate) {
            serial_puts("SELFTEST-GATE-OK\n");
            m3_selftest();
            m4_selftest();
            if (vfs_mounted())
                level = 4;
            level = m5_selftest();
            level = m6_selftest(level);
            level = m9_selftest(level, 1);
        } else {
            serial_puts("SELFTEST-SKIP\n");
            if (vfs_mounted()) {
                level = 4;
                tushi_stat_t st;
                if (vfs_stat_kernel("/bin/sh", &st) == 0 && !st.is_dir)
                    level = 5;
                if (vfs_stat_kernel("/bin/desktop", &st) == 0 &&
                    !st.is_dir)
                    level = 8;
            }
            level = m9_selftest(level, 0);
        }
        serial_puts("VERSION=" TUSHI_VERSION "\n");
        {
            /* Installed-system marker (M10): installer writes
             * /etc/user.conf; live disks do not have it. */
            static char uconf[256];
            int64_t n = vfs_mounted()
                ? vfs_read_file_kernel("/etc/user.conf", uconf,
                                       sizeof(uconf) - 1)
                : -1;
            if (n > 5) {
                uconf[n] = 0;
                int has_user = 0;
                for (int64_t i = 0; i + 5 < n; i++)
                    if (uconf[i] == 'u' && uconf[i + 1] == 's' &&
                        uconf[i + 2] == 'e' && uconf[i + 3] == 'r' &&
                        uconf[i + 4] == '=')
                        has_user = 1;
                if (has_user)
                    serial_puts("INSTALLED-USER-OK\n");
            }
        }
    }

    draw_screen(level);
    serial_puts("TUSHI-NEXT-BOOT-OK\n");
    if (level >= 5) {
        /* Init services (M11, ADR-010): only serviced runs as
         * root (declared service broker for installer/updater,
         * CAP_DISK). The desktop runs as uid/gid 1000 (utente
         * tushi) with CAP_DISPLAY only; the shell and every app
         * they spawn run as uid/gid 1000 with no capabilities.
         * Init respawns each service if it exits. */
        tushi_stat_t dst;
        int have_desktop = vfs_stat_kernel("/bin/desktop", &dst) == 0 &&
                           !dst.is_dir;
        int have_serviced =
            vfs_stat_kernel("/bin/serviced", &dst) == 0 && !dst.is_dir;
        int desktop_pid = -1, shell_pid = -1, serviced_pid = -1;
        int trial_confirmed = 0;
        if (g_boot.boot_flags & TUSHI_BOOT_FLAG_TRIAL)
            serial_puts("TRIAL-KERNEL-BOOT\n");
        for (;;) {
            if (have_serviced && serviced_pid < 0) {
                const char *argv[] = {"serviced"};
                spawn_opts_t opts;
                memset(&opts, 0, sizeof(opts));
                opts.path = "/bin/serviced";
                opts.argc = 1;
                opts.argv = argv;
                opts.uid = 0;
                opts.gid = 0;
                opts.caps = TUSHI_CAP_DISK;
                opts.parent_pid = 1;
                serviced_pid = process_spawn(&opts);
                if (serviced_pid < 0) {
                    klog(LOG_ERROR, "init",
                         "serviced spawn failed rc=%d",
                         (int64_t)serviced_pid);
                    have_serviced = 0;
                }
            }
            if (have_desktop && desktop_pid < 0) {
                const char *argv[] = {"desktop"};
                spawn_opts_t opts;
                memset(&opts, 0, sizeof(opts));
                opts.path = "/bin/desktop";
                opts.argc = 1;
                opts.argv = argv;
                opts.uid = 1000;
                opts.gid = 1000;
                opts.caps = TUSHI_CAP_DISPLAY;
                opts.parent_pid = 1;
                desktop_pid = process_spawn(&opts);
                if (desktop_pid < 0) {
                    klog(LOG_ERROR, "init",
                         "desktop spawn failed rc=%d",
                         (int64_t)desktop_pid);
                    have_desktop = 0;
                } else {
                    serial_puts("DESKTOP-UID1000\n");
                }
            }
            if (shell_pid < 0) {
                const char *argv[] = {"sh"};
                spawn_opts_t opts;
                memset(&opts, 0, sizeof(opts));
                opts.path = "/bin/sh";
                opts.argc = 1;
                opts.argv = argv;
                opts.uid = 1000;
                opts.gid = 1000;
                opts.caps = 0;
                opts.parent_pid = 1;
                shell_pid = process_spawn(&opts);
                if (shell_pid < 0) {
                    klog(LOG_ERROR, "init", "shell spawn failed rc=%d",
                         (int64_t)shell_pid);
                    break;
                }
                serial_puts("SHELL-UID1000\n");
            }
            /* Trial-boot confirmation (M11 ADR-011): only after
             * the desktop process actually owns the framebuffer
             * (init + desktop reached) spawn root updater confirm,
             * which commits slot+version. A kernel that panics or
             * never brings the desktop up never confirms and the
             * bootloader rolls back after 3 attempts. */
            if (!trial_confirmed &&
                (g_boot.boot_flags & TUSHI_BOOT_FLAG_TRIAL) &&
                desktop_pid > 0 &&
                sys_fb_owner() == desktop_pid) {
                const char *argv[] = {"updater", "confirm"};
                spawn_opts_t opts;
                memset(&opts, 0, sizeof(opts));
                opts.path = "/bin/updater";
                opts.argc = 2;
                opts.argv = argv;
                opts.uid = 0;
                opts.gid = 0;
                opts.caps = TUSHI_CAP_DISK;
                opts.parent_pid = 1;
                if (process_spawn(&opts) > 0) {
                    serial_puts("TRIAL-CONFIRM-SPAWN\n");
                    trial_confirmed = 1;
                }
            }
            task_sleep(10);
            /* Poll USB HID + network RX in task context so USB
             * input and net state stay live after boot (M9). */
            {
                extern int uhci_poll(void);
                extern void net_poll(void);
                (void)uhci_poll();
                net_poll();
            }
            int code = 0;
            if (serviced_pid > 0 &&
                task_wait_nohang(serviced_pid, &code) == 1) {
                klog(LOG_INFO, "init",
                     "serviced exited code=%d, respawn",
                     (int64_t)code);
                serviced_pid = -1;
                task_sleep(50);
            }
            if (desktop_pid > 0 &&
                task_wait_nohang(desktop_pid, &code) == 1) {
                klog(LOG_INFO, "init",
                     "desktop exited code=%d, respawn", (int64_t)code);
                serial_puts("DESKTOP-RESPAWN\n");
                desktop_pid = -1;
                task_sleep(50);
            }
            if (shell_pid > 0 &&
                task_wait_nohang(shell_pid, &code) == 1) {
                klog(LOG_INFO, "init", "shell exited code=%d, respawn",
                     (int64_t)code);
                serial_puts("SHELL-RESPAWN\n");
                shell_pid = -1;
            }
        }
    }
    for (;;)
        hal_hlt(); /* init idle-waits; scheduler runs other tasks */
}
