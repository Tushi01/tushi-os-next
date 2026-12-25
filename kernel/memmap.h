/* Pure memory-map accounting shared by the kernel and host tests. */
#ifndef TUSHI_KERNEL_MEMMAP_H
#define TUSHI_KERNEL_MEMMAP_H

#include <stdint.h>
#include <stddef.h>
#include "tushi/boot_info.h"

typedef struct {
    uint64_t regions;
    uint64_t conventional_bytes; /* free RAM the PMM may claim (M2) */
    uint64_t loader_bytes;       /* kernel/bootloader image + boot info */
    uint64_t total_bytes;        /* all described memory */
} memmap_stats;

static inline memmap_stats memmap_analyze(const void *map, uint64_t map_size,
                                          uint64_t desc_size)
{
    memmap_stats s = {0, 0, 0, 0};
    if (!map || desc_size < sizeof(tushi_mem_desc)) return s;
    const uint8_t *p = (const uint8_t *)map;
    if (desc_size > map_size) return s;
    for (uint64_t off = 0; off <= map_size - desc_size; off += desc_size) {
        const tushi_mem_desc *d = (const tushi_mem_desc *)(p + off);
        uint64_t bytes = d->number_of_pages * 4096ULL;
        s.regions++;
        s.total_bytes += bytes;
        if (d->type == TUSHI_MEM_CONVENTIONAL)
            s.conventional_bytes += bytes;
        else if (d->type == TUSHI_MEM_LOADER_CODE ||
                 d->type == TUSHI_MEM_LOADER_DATA)
            s.loader_bytes += bytes;
    }
    return s;
}

#endif
