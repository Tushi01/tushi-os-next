/* vmm.h - x86-64 four-level page tables (PML4/PDPT/PD/PT), pure logic.
 *
 * No hardware access: the caller supplies two callbacks, one turning a
 * physical address into a writable pointer (identity map, higher-half
 * offset, or a host test buffer) and one allocating a zeroable 4 KiB
 * frame for intermediate tables. Loading CR3 and flushing the TLB are
 * the kernel's job, not this module's.
 *
 * Entry bits follow the Intel SDM (vol. 3, paging structures):
 *   bit 0 P, 1 R/W, 2 U/S, 3 PWT, 4 PCD, 5 A, 6 D, 8 G, 63 XD.
 * Bit 7 is ambiguous and depends on the entry kind:
 *   - in a 4 KiB PTE, bit 7 is PAT;
 *   - in a PDE/PDPTE with the page-size bit set (huge page), bit 7 is
 *     PS and PAT moves to bit 12.
 * Hence three distinct constants below: VMM_HUGE and VMM_PAT_PTE share
 * the same value but apply to different entries, while VMM_PAT_PDE is
 * the PAT bit of a 2 MiB PDE. Never OR VMM_PAT_PTE into a PDE or
 * VMM_PAT_PDE into a PTE.
 *
 * Intermediate entries are created PRESENT|WRITE, plus USER when the
 * leaf flags request it (an existing intermediate entry gains USER if a
 * later mapping under it needs it). Unmapping never frees intermediate
 * tables: they stay allocated for reuse, which keeps unmap O(levels)
 * and avoids refcounting at this stage.
 */
#ifndef TUSHI_MM_VMM_H
#define TUSHI_MM_VMM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VMM_PRESENT   (1ULL << 0)
#define VMM_WRITE     (1ULL << 1)
#define VMM_USER      (1ULL << 2)
#define VMM_WT        (1ULL << 3)  /* PWT: write-through */
#define VMM_CD        (1ULL << 4)  /* PCD: cache disable */
#define VMM_ACCESSED  (1ULL << 5)
#define VMM_DIRTY     (1ULL << 6)
#define VMM_HUGE      (1ULL << 7)  /* PS: PDE/PDPTE huge page only */
#define VMM_PAT_PTE   (1ULL << 7)  /* PAT in a 4 KiB PTE only */
#define VMM_GLOBAL    (1ULL << 8)
#define VMM_PAT_PDE   (1ULL << 12) /* PAT in a 2 MiB PDE only */
#define VMM_NX        (1ULL << 63)

#define VMM_PAGE_SIZE      4096ULL
#define VMM_HUGE_PAGE_SIZE (2ULL * 1024 * 1024)
#define VMM_ADDR_MASK      0x000FFFFFFFFFF000ULL /* phys bits 12..51 */

typedef struct {
    uint64_t pml4_phys;
    void *(*phys_to_virt)(uint64_t phys, void *ctx);
    uint64_t (*alloc_frame)(void *ctx);
    void *ctx;
} vmm_t;

/* Encode a leaf/intermediate entry: phys masked to bits 12..51, flags
 * masked to the known bits above (including both PAT positions, since
 * this helper serves PTEs and huge PDEs; the caller picks the right
 * PAT constant for the entry kind). Available/software bits are dropped. */
uint64_t vmm_pte_encode(uint64_t phys, uint64_t flags);

/* Index of va in the table at the given level: 4=PML4, 3=PDPT, 2=PD,
 * 1=PT. Returns 0..511, or 0 for an out-of-range level. */
unsigned vmm_index(uint64_t va, int level);

/* 1 when va is canonical (bits 63..47 all equal to bit 47), else 0. */
int vmm_is_canonical(uint64_t va);

/* Initialise v over the PML4 frame at pml4_phys, zeroing it through
 * p2v. Returns 0 on success, -1 on null arguments or if p2v cannot
 * resolve the PML4. */
int vmm_init(vmm_t *v, uint64_t pml4_phys,
             void *(*p2v)(uint64_t, void *),
             uint64_t (*alloc)(void *), void *ctx);

/* Map one 4 KiB page. PRESENT is forced on the leaf. Intermediate
 * tables are allocated (and zeroed) as needed; if allocation fails
 * part-way, tables already created stay in place for a later retry.
 * Returns 0 on success, -1 on allocation failure, -2 on unaligned
 * va/pa or a non-canonical va, -3 when va is already mapped (including
 * by a huge page) - existing mappings are never silently overwritten. */
int vmm_map(vmm_t *v, uint64_t va, uint64_t pa, uint64_t flags);

/* Map one 2 MiB huge page (PDE with PS). va and pa must be 2 MiB
 * aligned. PRESENT and HUGE are forced. Same return codes as vmm_map. */
int vmm_map_2m(vmm_t *v, uint64_t va, uint64_t pa, uint64_t flags);

/* Remove the 4 KiB or 2 MiB mapping at va (va need not be page aligned;
 * the containing page is unmapped). old_pa_out, when non-NULL, receives
 * the physical base of the removed page. Intermediate tables are NOT
 * freed. Returns 0 on success, -1 when va is not mapped. */
int vmm_unmap(vmm_t *v, uint64_t va, uint64_t *old_pa_out);

/* Look up va. On success returns 0 and, for non-NULL outputs, stores the
 * leaf entry in *pte_out and its level in *level_out (1 for a 4 KiB
 * page, 2 for a 2 MiB page). Returns -1 when va is not mapped. */
int vmm_walk(const vmm_t *v, uint64_t va, uint64_t *pte_out,
             int *level_out);
int vmm_walk_leaf(const vmm_t *v, uint64_t va, uint64_t *pte_out);

/* Translate va to a full physical address including the in-page offset.
 * Returns 0 on success, -1 when va is not mapped or pa_out is NULL. */
int vmm_translate(const vmm_t *v, uint64_t va, uint64_t *pa_out);

/* Change the permission bits (PRESENT/WRITE/USER/NX) of the 4 KiB
 * leaf at va, preserving the physical address and cache bits.
 * 0 ok, -1 unmapped, -3 huge leaf. Caller flushes the TLB. */
int vmm_protect(vmm_t *v, uint64_t va, uint64_t flags);

#ifdef __cplusplus
}
#endif

#endif /* TUSHI_MM_VMM_H */
