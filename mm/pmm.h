/* pmm.h - Physical memory manager: bitmap of 4 KiB frames.
 *
 * Pure logic: no hardware access, no assembly, no dependency on the
 * kernel. The caller owns the bitmap storage and decides which regions
 * are usable (typically from the UEFI memory map).
 *
 * Bitmap convention: bit = 1 means the frame is used/reserved,
 * bit = 0 means the frame is free. Frame i covers physical addresses
 * [i * 4096, (i + 1) * 4096).
 *
 * Invariant: usable_frames == free_frames + (frames currently allocated
 * out of the usable pool). pmm_free_region() adds frames to the usable
 * pool, pmm_reserve_region() removes free frames from it, and
 * pmm_alloc_frame()/pmm_free_frame() only move frames between the free
 * and allocated sides without changing usable_frames. Callers must not
 * pmm_free_frame() a frame that was never allocated (e.g. a reserved
 * frame) or re-run pmm_free_region() over frames that are currently
 * allocated: the bitmap cannot distinguish "reserved" from "allocated",
 * so such misuse would break the invariant.
 *
 * Frame 0 (physical address 0) is never handed out and never freed:
 * 0 is the allocation-failure sentinel.
 */
#ifndef TUSHI_MM_PMM_H
#define TUSHI_MM_PMM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PMM_FRAME_SIZE 4096ULL

typedef struct {
    uint8_t *bitmap;       /* used bits, first half of the bitmap area */
    uint8_t *usable_bitmap; /* usable bits, second half (review M4:
                             * distinguishes reserved from allocated so
                             * pmm_free_frame can reject reserved frames) */
    uint64_t bitmap_bytes;
    uint64_t max_phys;
    uint64_t total_frames;
    uint64_t usable_frames;
    uint64_t free_frames;
    uint64_t alloc_hint; /* frame index where the next search starts */
} pmm_t;

/* Bytes of bitmap needed to track all frames below max_phys (two
 * bitmaps: used + usable).
 * max_phys is an exclusive upper bound; a trailing partial frame is
 * tracked (and stays used unless a free region fully contains it). */
uint64_t pmm_bitmap_bytes_needed(uint64_t max_phys);

/* Initialise with every frame used and usable_frames == free_frames == 0.
 * Returns 0 on success, -1 on invalid arguments or a too-small bitmap. */
int pmm_init(pmm_t *p, uint8_t *bitmap, uint64_t bitmap_bytes,
             uint64_t max_phys);

/* Free the frames entirely contained in [base, base + len) (the range is
 * aligned inward). Each used->free transition increments free_frames and
 * usable_frames; frames already free are not double counted, so
 * overlapping regions are safe. Frame 0 is always skipped. */
void pmm_free_region(pmm_t *p, uint64_t base, uint64_t len);

/* Reserve the frames intersecting [base, base + len) (the range is
 * aligned outward). Each free->used transition decrements free_frames
 * and usable_frames; frames already used are left unchanged. */
void pmm_reserve_region(pmm_t *p, uint64_t base, uint64_t len);

/* Allocate one frame. Returns its physical address (4096-aligned, never
 * 0) or 0 when exhausted. The search starts at alloc_hint and wraps
 * around, so free frames before the hint are still found. */
uint64_t pmm_alloc_frame(pmm_t *p);

/* Allocate n physically contiguous frames (DMA queues, M4).
 * Returns the base physical address or 0 when no run fits. Free
 * each frame individually with pmm_free_frame(). */
uint64_t pmm_alloc_contiguous(pmm_t *p, uint64_t n);

/* Free a frame previously returned by pmm_alloc_frame().
 * Returns 0 on success, -1 on double free (frame already free),
 * -2 on an invalid address (unaligned, out of range, or frame 0). */
int pmm_free_frame(pmm_t *p, uint64_t phys);

/* Returns 1 if the frame is used, 0 if free, -1 if phys is invalid
 * (unaligned or out of range). Frame 0 reports used. */
int pmm_is_used(const pmm_t *p, uint64_t phys);

#ifdef __cplusplus
}
#endif

#endif /* TUSHI_MM_PMM_H */
