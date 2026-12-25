/* Global Descriptor Table and Task State Segment.
 *
 * Long mode mostly ignores segmentation, but the CPU still needs a GDT
 * with a 64-bit kernel code segment, and a TSS for the ring-0 stack
 * (rsp0) and the IST stacks used by critical exceptions (#DF).
 * User segments are prepared now so M3+ does not reshuffle selectors;
 * nothing runs in ring 3 yet. */
#ifndef TUSHI_ARCH_X86_64_GDT_H
#define TUSHI_ARCH_X86_64_GDT_H

#include <stdint.h>

/* Segment selectors (index << 3, RPL 0; user selectors get RPL 3 when
 * loaded into a segment register by ring-3 code). */
#define GDT_KERNEL_CS 0x08
#define GDT_KERNEL_DS 0x10
#define GDT_USER_DS   0x18
#define GDT_USER_CS   0x20
#define GDT_TSS       0x28

/* One 8-byte segment descriptor. A TSS descriptor is 16 bytes: one of
 * these followed by a second entry holding base bits 63:32. */
typedef struct __attribute__((packed)) {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t base_mid;
    uint8_t access;
    uint8_t granularity; /* high nibble: G/DB/L/AVL flags, low: limit 19:16 */
    uint8_t base_high;
} gdt_entry;

/* 64-bit TSS. Only rsp0 and ist[0] are used so far; iomap_base points
 * past the end of the structure, i.e. no I/O permission bitmap. */
typedef struct __attribute__((packed)) {
    uint32_t reserved0;
    uint64_t rsp[3];
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} tss_t;

_Static_assert(sizeof(gdt_entry) == 8, "gdt_entry must be 8 bytes");
_Static_assert(sizeof(tss_t) == 104, "tss_t must be 104 bytes");

/* Encode one descriptor. `flags` is the high nibble of the granularity
 * byte (G=0x8, DB=0x4, L=0x2, AVL=0x1). Pure function, host-testable. */
void gdt_encode(gdt_entry *e, uint64_t base, uint32_t limit,
                uint8_t access, uint8_t flags);

/* Build and load the GDT + TSS, reload all segment registers and load
 * the task register. `rsp0` is the ring-0 stack top for interrupts
 * from ring 3; `ist1_top` is the IST1 stack top (used by #DF).
 * Safe to call while running higher-half: the table address handed to
 * lgdt is the (high) virtual address of the static table. */
void gdt_init(uint64_t rsp0, uint64_t ist1_top);

/* Update the ring-0 stack pointer in the TSS (per-task in M3+). */
void gdt_set_rsp0(uint64_t rsp0);
void gdt_set_ist1(uint64_t ist1_top);

#endif /* TUSHI_ARCH_X86_64_GDT_H */
