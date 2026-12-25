/* Tushi OS NEXT boot protocol (ADR-005).
 * Versioned struct handed from the UEFI bootloader to the kernel.
 * All pointers are physical addresses; at handoff the CPU is in long mode
 * with the identity mapping left by UEFI firmware. The kernel must copy
 * anything it needs before it replaces the page tables (Milestone 2). */
#ifndef TUSHI_BOOT_INFO_H
#define TUSHI_BOOT_INFO_H

#include <stdint.h>

#define TUSHI_BOOT_MAGIC 0x54555348494e5854ULL /* "TUSHINXT" */
#define TUSHI_BOOT_VERSION 1u

/* boot_flags bits (M11): self-test gate + A/B trial state. */
#define TUSHI_BOOT_FLAG_SELFTEST (1u << 0) /* \SELFTEST on ESP or
                                              /etc/selftest on root:
                                              live/test image only */
#define TUSHI_BOOT_FLAG_SLOT_B   (1u << 1) /* booted slot B */
#define TUSHI_BOOT_FLAG_TRIAL    (1u << 2) /* unconfirmed trial boot */
#define TUSHI_BOOT_FLAG_NOAPIC   (1u << 3) /* \NOAPIC on ESP: force
                                              PIC+PIT fallback (test
                                              and real-hw recovery) */
#define TUSHI_BOOT_FLAG_TRIES_SHIFT 8      /* trial attempt count */
#define TUSHI_BOOT_FLAG_TRIES_MASK  (0xffu << 8)

/* UEFI GOP pixel formats we understand. */
#define TUSHI_PIXEL_RGBX 0u /* bytes in memory: R,G,B,reserved */
#define TUSHI_PIXEL_BGRX 1u /* bytes in memory: B,G,R,reserved */
#define TUSHI_PIXEL_BITMASK 2u
#define TUSHI_PIXEL_BLT_ONLY 3u

typedef struct {
    uint64_t magic;          /* TUSHI_BOOT_MAGIC */
    uint32_t version;        /* TUSHI_BOOT_VERSION */
    uint32_t struct_size;    /* sizeof(tushi_boot_info) as filled by loader */

    /* GOP framebuffer (0 base = no framebuffer available). */
    uint64_t fb_base;
    uint64_t fb_size;
    uint32_t fb_width;
    uint32_t fb_height;
    uint32_t fb_stride;      /* pixels per scan line */
    uint32_t fb_pixel_format;

    /* UEFI memory map as returned by GetMemoryMap at ExitBootServices. */
    uint64_t memmap_addr;
    uint64_t memmap_size;    /* bytes */
    uint64_t memmap_desc_size;
    uint32_t memmap_desc_version;
    uint32_t boot_flags; /* TUSHI_BOOT_FLAG_* (was reserved0; old
                            bootloaders write 0, old kernels ignore) */

    uint64_t acpi_rsdp;      /* physical address, 0 if not found */

    uint64_t kernel_base;    /* physical load base of kernel image */
    uint64_t kernel_size;    /* bytes, including BSS */
    uint64_t kernel_entry;
    uint64_t stack_top;      /* initial kernel stack (already in use) */
} tushi_boot_info;

/* UEFI memory descriptor (also used by host tests). */
typedef struct {
    uint32_t type;
    uint32_t reserved;
    uint64_t physical_start;
    uint64_t virtual_start;
    uint64_t number_of_pages;
    uint64_t attribute;
} tushi_mem_desc;

/* UEFI memory types (subset). */
#define TUSHI_MEM_RESERVED 0u
#define TUSHI_MEM_LOADER_CODE 1u
#define TUSHI_MEM_LOADER_DATA 2u
#define TUSHI_MEM_BOOT_CODE 3u
#define TUSHI_MEM_BOOT_DATA 4u
#define TUSHI_MEM_RUNTIME_CODE 5u
#define TUSHI_MEM_RUNTIME_DATA 6u
#define TUSHI_MEM_CONVENTIONAL 7u
#define TUSHI_MEM_UNUSABLE 8u
#define TUSHI_MEM_ACPI_RECLAIM 9u
#define TUSHI_MEM_ACPI_NVS 10u
#define TUSHI_MEM_MMIO 11u
#define TUSHI_MEM_MMIO_PORT 12u

#endif
