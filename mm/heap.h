/* heap.h - Free-list heap over a fixed arena. Pure logic, no hardware.
 *
 * The arena is tiled by contiguous blocks. Every block starts with a
 * 32-byte header (magic, total block size, data offset, free-list link);
 * the word just before the returned pointer stores the offset back to
 * the header, which is how arbitrary alignment is supported and how
 * heap_free() finds and validates the block.
 *
 * Allocation is first-fit over an address-ordered free list, splitting
 * the tail of a block when the remainder can stand alone. Freeing
 * inserts the block back in address order and coalesces it with
 * physically adjacent free neighbours on both sides, so freeing
 * everything always restores one arena-sized block. Freed payload bytes
 * are poisoned with 0xDD to surface use-after-free.
 *
 * used_bytes counts whole allocated blocks (header and alignment
 * padding included), so used_bytes + heap_free_bytes() equals the arena
 * size rounded down to a multiple of 16. alloc_count/free_count are
 * cumulative counts of successful operations.
 *
 * The arena is fixed: growing it (mapping fresh pages and handing them
 * to a new heap or an extension routine) is the kernel's job.
 */
#ifndef TUSHI_MM_HEAP_H
#define TUSHI_MM_HEAP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t *base;
    uint64_t size;
    uint64_t used_bytes;
    uint64_t alloc_count;
    uint64_t free_count;
    void *free_list; /* first free block header, address-ordered */
} heap_t;

/* Initialise over [base, base + size) as one free block. base must be
 * 16-byte aligned and size at least 4096. Returns 0, or -1 otherwise. */
int heap_init(heap_t *h, void *base, uint64_t size);

/* Allocate size bytes aligned to align (a power of two, 1..4096; the
 * result is always at least 16-byte aligned). Returns NULL for size 0,
 * an invalid alignment, or when no free block fits. */
void *heap_alloc(heap_t *h, uint64_t size, uint64_t align);

/* Free a pointer returned by heap_alloc(). Returns 0 on success, -1 for
 * NULL, a pointer outside the arena, a pointer that is not the start of
 * a live allocation, or a double free (detected via the header magic). */
int heap_free(heap_t *h, void *ptr);

/* Total bytes in free blocks, headers included. 0 for a NULL heap. */
uint64_t heap_free_bytes(const heap_t *h);

/* Size of the largest free block, header included; equals
 * heap_free_bytes() when the arena is one coalesced block. */
uint64_t heap_largest_free(const heap_t *h);

#ifdef __cplusplus
}
#endif

#endif /* TUSHI_MM_HEAP_H */
