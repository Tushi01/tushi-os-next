/* Shared kernel state and helpers (M3+). main.c owns the globals;
 * scheduler/process/syscall/fs modules use them through here. */
#ifndef TUSHI_KERNEL_KERNEL_H
#define TUSHI_KERNEL_KERNEL_H

#include <stdint.h>
#include <stddef.h>
#include "pmm.h"
#include "vmm.h"
#include "heap.h"
#include "fb.h"

/* VA layout (ADR-006). */
#define KERNEL_VBASE 0xFFFFFFFF80000000ULL
#define KERNEL_PBASE 0x100000ULL
#define DIRECT_BASE  0xFFFF800000000000ULL
#define FB_VBASE     0xFFFF900000000000ULL
#define HEAP_VBASE   0xFFFFA00000000000ULL
#define STACK_VBASE  0xFFFFB00000000000ULL
#define IST_VBASE    0xFFFFB00000100000ULL
/* Per-task kernel stacks: slot i at KSTACK_BASE + i*1MiB, guard page
 * at the slot base, 16 pages of stack above it. Same PML4 entry as
 * STACK_VBASE, so the shared PDPT makes them visible in every
 * process address space. */
#define KSTACK_BASE  0xFFFFB00010000000ULL
#define KSTACK_SLOT  0x100000ULL
#define KSTACK_PAGES 16u
/* Device MMIO window (M9): bump-allocated, UC+NX, never unmapped
 * (drivers live for the whole boot). Same PML4 slot family as the
 * direct map so process address spaces share it via the kernel half. */
#define MMIO_VBASE   0xFFFFD00000000000ULL
#define MMIO_VSIZE   0x0000010000000000ULL /* 1 TiB of VA, bump only */

#define TUSHI_VERSION "0.1.0-rc1"

extern pmm_t g_pmm;
extern vmm_t g_vmm;
extern heap_t g_heap;
extern framebuffer g_fb;
extern int g_fb_ok;
extern uint64_t g_fb_phys; /* GOP framebuffer physical base (M7) */
extern uint64_t g_fb_size;
extern uint64_t g_ram_mib_pub;
extern uint64_t g_acpi_rsdp; /* physical RSDP from boot-info, 0 if none */

/* IRQ/preemption-safe wrappers (spinlock + cli, single CPU). */
void *kmalloc(uint64_t size);
void kfree(void *ptr);
uint64_t frame_alloc(void);      /* 0 on exhaustion, not zeroed */
uint64_t frame_alloc_zero(void); /* zeroed via direct map */
void frame_free(uint64_t pa);
uint64_t frames_free_count(void);
uint64_t frames_alloc_contiguous(uint32_t n); /* zeroed, DMA */
void *phys_ptr(uint64_t pa); /* direct-map pointer */
uint64_t kernel_pml4_phys(void);
int kernel_map(uint64_t va, uint64_t pa, uint64_t flags);
int kernel_unmap(uint64_t va, uint64_t *old_pa);
/* Map device MMIO [pa, pa+size) uncached+NX at a fresh kernel VA.
 * Returns the VA for pa (page offset preserved) or NULL. Mappings are
 * permanent (driver lifetime = boot lifetime). */
void *kernel_mmio_map(uint64_t pa, uint64_t size);

void *memset(void *dst, int c, size_t n);
void *memcpy(void *dst, const void *src, size_t n);
size_t kstrlen(const char *s);
int kstrcmp(const char *a, const char *b);

#endif
