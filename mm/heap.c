/* heap.c - Address-ordered free-list heap with coalescing. See heap.h. */
#include "heap.h"

#include <stddef.h>

#define HEAP_MAGIC_ALLOC 0x484541505F414C4CULL /* "HEAP_ALL" */
#define HEAP_MAGIC_FREE  0x484541505F465245ULL /* "HEAP_FRE" */
#define HEAP_POISON      0xDD

/* Block header, 32 bytes at the start of every block. next_free is only
 * meaningful while the block is free. data_offset is the distance from
 * the header to the user pointer (allocated blocks only); the same value
 * is stored in the word at user_ptr - 8 so heap_free() can find the
 * header without knowing the alignment that was requested. */
typedef struct heap_block {
    uint64_t magic;
    uint64_t size; /* total block size, header included, multiple of 16 */
    uint64_t data_offset;
    struct heap_block *next_free;
} heap_block_t;

/* Smallest block that can stand alone: header + back-offset word +
 * minimum 16-byte payload slot (data starts at offset 48). */
#define HEAP_MIN_BLOCK 64ULL
#define HEAP_MIN_DATA_OFFSET 48ULL

static uint64_t align_up(uint64_t x, uint64_t align)
{
    return (x + align - 1) & ~(align - 1);
}

static int valid_heap(const heap_t *h)
{
    return h != NULL && h->base != NULL && h->size >= 4096;
}

int heap_init(heap_t *h, void *base, uint64_t size)
{
    if (h == NULL || base == NULL || size < 4096)
        return -1;
    if (((uintptr_t)base & 15u) != 0)
        return -1;

    h->base = (uint8_t *)base;
    h->size = size;
    h->used_bytes = 0;
    h->alloc_count = 0;
    h->free_count = 0;

    heap_block_t *block = (heap_block_t *)base;
    block->magic = HEAP_MAGIC_FREE;
    block->size = size & ~15ULL; /* tail bytes < 16 stay unused */
    block->data_offset = 0;
    block->next_free = NULL;
    h->free_list = block;
    return 0;
}

void *heap_alloc(heap_t *h, uint64_t size, uint64_t align)
{
    if (!valid_heap(h) || size == 0)
        return NULL;
    if (align == 0 || align > 4096 || (align & (align - 1)) != 0)
        return NULL;
    if (size > h->size)
        return NULL; /* also keeps the additions below wrap-free */
    if (align < 16)
        align = 16;

    heap_block_t *prev = NULL;
    heap_block_t *block = (heap_block_t *)h->free_list;
    while (block != NULL) {
        if (block->magic != HEAP_MAGIC_FREE)
            return NULL; /* corrupted free list: fail, do not wander */
        uint8_t *start = (uint8_t *)block;
        /* User pointer: aligned, with room for header + back-offset. */
        uintptr_t user = align_up((uintptr_t)start + HEAP_MIN_DATA_OFFSET,
                                  align);
        uint64_t offset = (uint64_t)(user - (uintptr_t)start);
        uint64_t needed = align_up(offset + size, 16);

        if (needed <= block->size) {
            uint64_t rest = block->size - needed;
            if (rest >= HEAP_MIN_BLOCK) {
                /* Split: the tail stays free, in place in the list
                 * (address order is preserved: it sits between this
                 * block and the next free block). */
                heap_block_t *tail =
                    (heap_block_t *)(start + needed);
                tail->magic = HEAP_MAGIC_FREE;
                tail->size = rest;
                tail->data_offset = 0;
                tail->next_free = block->next_free;
                if (prev != NULL)
                    prev->next_free = tail;
                else
                    h->free_list = tail;
                block->size = needed;
            } else {
                /* Remainder too small to stand alone: consume it. */
                if (prev != NULL)
                    prev->next_free = block->next_free;
                else
                    h->free_list = block->next_free;
            }

            block->magic = HEAP_MAGIC_ALLOC;
            block->data_offset = offset;
            block->next_free = NULL;
            /* Back-offset word, written byte-wise so heap_free() can
             * read it back byte-wise from a possibly misaligned bogus
             * pointer without undefined behaviour. */
            for (int i = 0; i < 8; i++)
                ((uint8_t *)(user - 8))[i] =
                    (uint8_t)(offset >> (8 * i));
            h->used_bytes += block->size;
            h->alloc_count++;
            return (void *)user;
        }
        prev = block;
        block = block->next_free;
    }
    return NULL;
}

int heap_free(heap_t *h, void *ptr)
{
    if (!valid_heap(h) || ptr == NULL)
        return -1;
    uintptr_t user = (uintptr_t)ptr;
    uintptr_t arena = (uintptr_t)h->base;
    /* The back-offset word at ptr - 8 must lie inside the arena. */
    if (user < arena + HEAP_MIN_DATA_OFFSET || user >= arena + h->size)
        return -1;

    uint64_t offset = 0;
    for (int i = 0; i < 8; i++)
        offset |= (uint64_t)((const uint8_t *)(user - 8))[i] << (8 * i);
    if (offset < HEAP_MIN_DATA_OFFSET || offset > 4096 + HEAP_MIN_DATA_OFFSET ||
        (offset & 15u) != 0 || offset > user - arena)
        return -1;

    heap_block_t *block = (heap_block_t *)(user - offset);
    if (((uintptr_t)block & 15u) != 0)
        return -1;
    if ((uint64_t)((uint8_t *)block - h->base) > h->size - 32)
        return -1; /* header would stick out of the arena */
    if (block->magic != HEAP_MAGIC_ALLOC)
        return -1; /* double free, or not an allocation start */
    if (block->data_offset != offset)
        return -1;
    if (block->size < HEAP_MIN_BLOCK || (block->size & 15u) != 0 ||
        (uint64_t)((uint8_t *)block - h->base) + block->size > h->size)
        return -1;

    /* Find the insertion point in the address-ordered free list before
     * mutating anything, so a rejected free leaves the heap untouched. */
    heap_block_t *prev = NULL;
    heap_block_t *next = (heap_block_t *)h->free_list;
    while (next != NULL && (uint8_t *)next < (uint8_t *)block) {
        prev = next;
        next = next->next_free;
    }
    if (next == block)
        return -1; /* already on the free list; magic said otherwise */

    /* Poison the payload (not the header, not the back-offset word, so
     * a double free is still recognised). Volatile: no implicit memset. */
    {
        volatile uint8_t *p = (volatile uint8_t *)ptr;
        uint64_t payload = block->size - offset;
        for (uint64_t i = 0; i < payload; i++)
            p[i] = HEAP_POISON;
    }

    h->used_bytes -= block->size;
    h->free_count++;
    block->magic = HEAP_MAGIC_FREE;
    block->data_offset = 0;

    /* Insert at the point found above, coalescing with physically
     * adjacent free neighbours on both sides. */
    if (next != NULL &&
        (uint8_t *)block + block->size == (uint8_t *)next) {
        block->size += next->size; /* absorb the following block */
        next = next->next_free;
    }
    block->next_free = next;

    if (prev != NULL &&
        (uint8_t *)prev + prev->size == (uint8_t *)block) {
        prev->size += block->size; /* absorbed by the preceding block */
        prev->next_free = next;
        /* block's header now sits inside prev's payload; its FREE magic
         * remains, so a double free of the same pointer is rejected. */
    } else if (prev != NULL) {
        prev->next_free = block;
    } else {
        h->free_list = block;
    }
    return 0;
}

uint64_t heap_free_bytes(const heap_t *h)
{
    if (!valid_heap(h))
        return 0;
    uint64_t total = 0;
    const heap_block_t *block = (const heap_block_t *)h->free_list;
    while (block != NULL) {
        if (block->magic != HEAP_MAGIC_FREE)
            break; /* corrupted list: report what was verified */
        total += block->size;
        if (block->next_free != NULL &&
            (const uint8_t *)block->next_free <= (const uint8_t *)block)
            break; /* address order broken: stop, do not loop forever */
        block = block->next_free;
    }
    return total;
}

uint64_t heap_largest_free(const heap_t *h)
{
    if (!valid_heap(h))
        return 0;
    uint64_t largest = 0;
    const heap_block_t *block = (const heap_block_t *)h->free_list;
    while (block != NULL) {
        if (block->magic != HEAP_MAGIC_FREE)
            break;
        if (block->size > largest)
            largest = block->size;
        if (block->next_free != NULL &&
            (const uint8_t *)block->next_free <= (const uint8_t *)block)
            break;
        block = block->next_free;
    }
    return largest;
}
