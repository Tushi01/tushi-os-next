/* pmm.c - Bitmap physical memory manager. See pmm.h. */
#include "pmm.h"

#include <stddef.h>

static int bit_test(const pmm_t *p, uint64_t frame)
{
    return (p->bitmap[frame / 8] >> (frame % 8)) & 1u;
}

static void bit_set(pmm_t *p, uint64_t frame)
{
    p->bitmap[frame / 8] =
        (uint8_t)(p->bitmap[frame / 8] | (uint8_t)(1u << (frame % 8)));
}

static void bit_clear(pmm_t *p, uint64_t frame)
{
    p->bitmap[frame / 8] =
        (uint8_t)(p->bitmap[frame / 8] & (uint8_t)~(1u << (frame % 8)));
}

/* Saturating base + len so a wrapping range clamps to the top instead
 * of wrapping back to low addresses. */
/* ceil(a / PMM_FRAME_SIZE) without overflow. */
static uint64_t frames_ceil(uint64_t a)
{
    return a / PMM_FRAME_SIZE + ((a % PMM_FRAME_SIZE) != 0);
}

static uint64_t range_end(uint64_t base, uint64_t len)
{
    uint64_t end = base + len;
    return (end < base) ? UINT64_MAX : end;
}

uint64_t pmm_bitmap_bytes_needed(uint64_t max_phys)
{
    uint64_t frames = frames_ceil(max_phys);
    return 2 * ((frames + 7) / 8); /* used bitmap + usable bitmap */
}

static int usable_test(const pmm_t *p, uint64_t frame)
{
    return (p->usable_bitmap[frame / 8] >> (frame % 8)) & 1u;
}
static void usable_set(pmm_t *p, uint64_t frame, int on)
{
    if (on)
        p->usable_bitmap[frame / 8] |= (uint8_t)(1u << (frame % 8));
    else
        p->usable_bitmap[frame / 8] &= (uint8_t)~(1u << (frame % 8));
}

int pmm_init(pmm_t *p, uint8_t *bitmap, uint64_t bitmap_bytes,
             uint64_t max_phys)
{
    if (p == NULL || bitmap == NULL || max_phys == 0)
        return -1;
    if (bitmap_bytes < pmm_bitmap_bytes_needed(max_phys))
        return -1;

    p->bitmap = bitmap;
    p->usable_bitmap = bitmap + pmm_bitmap_bytes_needed(max_phys) / 2;
    p->bitmap_bytes = bitmap_bytes;
    p->max_phys = max_phys;
    p->total_frames = frames_ceil(max_phys);
    p->usable_frames = 0;
    p->free_frames = 0;
    p->alloc_hint = 1;

    /* Every frame starts used; padding bits past total_frames too.
     * Volatile writes keep the compiler from turning this loop into a
     * memset call, which a freestanding kernel may not provide yet. */
    {
        volatile uint8_t *b = bitmap;
        uint64_t half = pmm_bitmap_bytes_needed(max_phys) / 2;
        for (uint64_t i = 0; i < half; i++)
            b[i] = 0xFF; /* all used */
        for (uint64_t i = half; i < bitmap_bytes; i++)
            b[i] = 0x00; /* none usable */
    }
    return 0;
}

void pmm_free_region(pmm_t *p, uint64_t base, uint64_t len)
{
    if (p == NULL || p->bitmap == NULL || len == 0)
        return;

    /* Align inward: only frames entirely inside the range. */
    uint64_t first = frames_ceil(base);
    uint64_t end = range_end(base, len) / PMM_FRAME_SIZE; /* exclusive */
    if (first < 1)
        first = 1; /* frame 0 is never freed */
    if (end > p->total_frames)
        end = p->total_frames;

    for (uint64_t f = first; f < end; f++) {
        if (!usable_test(p, f)) {
            usable_set(p, f, 1);
            if (bit_test(p, f)) {
                bit_clear(p, f);
                p->free_frames++;
                p->usable_frames++;
            }
        }
    }
}

void pmm_reserve_region(pmm_t *p, uint64_t base, uint64_t len)
{
    if (p == NULL || p->bitmap == NULL || len == 0)
        return;

    /* Align outward: every frame the range touches. */
    uint64_t first = base / PMM_FRAME_SIZE;
    uint64_t end_addr = range_end(base, len);
    uint64_t end = (end_addr == UINT64_MAX) ? p->total_frames
                                             : frames_ceil(end_addr);
    if (end > p->total_frames)
        end = p->total_frames;

    for (uint64_t f = first; f < end; f++) {
        if (usable_test(p, f)) {
            usable_set(p, f, 0);
            p->usable_frames--;
            if (!bit_test(p, f)) {
                bit_set(p, f);
                p->free_frames--;
            }
        }
    }
}

/* Scan frames [first, end) for a free one; returns its index or
 * total_frames when there is none. Whole used bytes are skipped. */
static uint64_t scan_free(const pmm_t *p, uint64_t first, uint64_t end)
{
    uint64_t f = first;
    while (f < end) {
        if ((f % 8) == 0 && f + 8 <= end && p->bitmap[f / 8] == 0xFF) {
            f += 8;
            continue;
        }
        if (!bit_test(p, f))
            return f;
        f++;
    }
    return p->total_frames;
}

uint64_t pmm_alloc_frame(pmm_t *p)
{
    if (p == NULL || p->bitmap == NULL || p->free_frames == 0 ||
        p->total_frames <= 1)
        return 0;

    uint64_t start = p->alloc_hint;
    if (start < 1 || start >= p->total_frames)
        start = 1;

    uint64_t f = scan_free(p, start, p->total_frames);
    if (f >= p->total_frames)
        f = scan_free(p, 1, start); /* wrap: frames before the hint */
    if (f >= p->total_frames)
        return 0; /* bitmap disagrees with free_frames; fail safe */

    bit_set(p, f);
    p->free_frames--;
    p->alloc_hint = (f + 1 < p->total_frames) ? f + 1 : 1;
    return f * PMM_FRAME_SIZE;
}

int pmm_free_frame(pmm_t *p, uint64_t phys)
{
    if (p == NULL || p->bitmap == NULL)
        return -2;
    if (phys == 0 || (phys % PMM_FRAME_SIZE) != 0)
        return -2;
    uint64_t f = phys / PMM_FRAME_SIZE;
    if (f >= p->total_frames)
        return -2;
    if (!usable_test(p, f))
        return -1; /* reserved / never usable: not ours to free */
    if (!bit_test(p, f))
        return -1; /* double free */

    bit_clear(p, f);
    p->free_frames++;
    if (f < p->alloc_hint)
        p->alloc_hint = f; /* reuse promptly */
    return 0;
}

int pmm_is_used(const pmm_t *p, uint64_t phys)
{
    if (p == NULL || p->bitmap == NULL)
        return -1;
    if ((phys % PMM_FRAME_SIZE) != 0)
        return -1;
    uint64_t f = phys / PMM_FRAME_SIZE;
    if (f >= p->total_frames)
        return -1;
    return bit_test(p, f);
}

uint64_t pmm_alloc_contiguous(pmm_t *p, uint64_t n)
{
    if (p == NULL || p->bitmap == NULL || n == 0 ||
        p->free_frames < n || p->total_frames <= 1)
        return 0;
    uint64_t run_start = 1, run_len = 0;
    for (uint64_t f = 1; f < p->total_frames; f++) {
        if (!bit_test(p, f) && usable_test(p, f)) {
            if (run_len == 0)
                run_start = f;
            if (++run_len == n) {
                for (uint64_t i = 0; i < n; i++)
                    bit_set(p, run_start + i);
                p->free_frames -= n;
                return run_start * PMM_FRAME_SIZE;
            }
        } else {
            run_len = 0;
        }
    }
    return 0;
}
