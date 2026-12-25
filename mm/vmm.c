/* vmm.c - x86-64 four-level page tables, pure logic. See vmm.h. */
#include "vmm.h"

#include <stddef.h>

/* Bits vmm_pte_encode() lets through: 0..8, PAT_PDE (12) and NX (63). */
#define VMM_KNOWN_FLAGS                                                    \
    (VMM_PRESENT | VMM_WRITE | VMM_USER | VMM_WT | VMM_CD |                \
     VMM_ACCESSED | VMM_DIRTY | VMM_HUGE | VMM_GLOBAL | VMM_PAT_PDE |      \
     VMM_NX)

uint64_t vmm_pte_encode(uint64_t phys, uint64_t flags)
{
    return (phys & VMM_ADDR_MASK) | (flags & VMM_KNOWN_FLAGS);
}

unsigned vmm_index(uint64_t va, int level)
{
    if (level < 1 || level > 4)
        return 0;
    return (unsigned)((va >> (12 + 9 * (level - 1))) & 0x1FFULL);
}

int vmm_is_canonical(uint64_t va)
{
    uint64_t top = va >> 47; /* bit 47 plus everything above it */
    return top == 0 || top == 0x1FFFFULL;
}

static void zero_table(void *table)
{
    /* Volatile writes: no implicit memset in freestanding builds. */
    volatile uint64_t *e = (volatile uint64_t *)table;
    for (int i = 0; i < 512; i++)
        e[i] = 0;
}

static uint64_t *table_ptr(const vmm_t *v, uint64_t phys)
{
    return (uint64_t *)v->phys_to_virt(phys, v->ctx);
}

int vmm_init(vmm_t *v, uint64_t pml4_phys,
             void *(*p2v)(uint64_t, void *),
             uint64_t (*alloc)(void *), void *ctx)
{
    if (v == NULL || p2v == NULL || alloc == NULL)
        return -1;
    void *pml4 = p2v(pml4_phys, ctx);
    if (pml4 == NULL)
        return -1;

    v->pml4_phys = pml4_phys;
    v->phys_to_virt = p2v;
    v->alloc_frame = alloc;
    v->ctx = ctx;
    zero_table(pml4);
    return 0;
}

/* Descend from the PML4 to the table at stop_level (2 = PD, 1 = PT),
 * creating intermediate tables as needed. On success returns 0 and
 * stores the table pointer in *table_out. Returns -1 on allocation
 * failure, -3 when a huge page blocks the descent. */
static int descend(vmm_t *v, uint64_t va, uint64_t leaf_flags,
                   int stop_level, uint64_t **table_out)
{
    uint64_t table_phys = v->pml4_phys;
    for (int level = 4; level > stop_level; level--) {
        uint64_t *table = table_ptr(v, table_phys);
        if (table == NULL)
            return -1;
        uint64_t *entry = &table[vmm_index(va, level)];

        if ((*entry & VMM_PRESENT) == 0) {
            uint64_t frame = v->alloc_frame(v->ctx);
            if (frame == 0)
                return -1;
            void *new_table = v->phys_to_virt(frame, v->ctx);
            if (new_table == NULL)
                return -1;
            zero_table(new_table);
            uint64_t flags = VMM_PRESENT | VMM_WRITE;
            if (leaf_flags & VMM_USER)
                flags |= VMM_USER;
            *entry = vmm_pte_encode(frame, flags);
        } else if (level < 4 && (*entry & VMM_HUGE) != 0) {
            return -3; /* huge page already covers this va */
        } else if ((leaf_flags & VMM_USER) != 0 &&
                   (*entry & VMM_USER) == 0) {
            *entry |= VMM_USER; /* let the user leaf be reachable */
        }
        table_phys = *entry & VMM_ADDR_MASK;
    }

    uint64_t *table = table_ptr(v, table_phys);
    if (table == NULL)
        return -1;
    *table_out = table;
    return 0;
}

static int valid_vmm(const vmm_t *v)
{
    return v != NULL && v->phys_to_virt != NULL && v->alloc_frame != NULL;
}

int vmm_map(vmm_t *v, uint64_t va, uint64_t pa, uint64_t flags)
{
    if (!valid_vmm(v))
        return -1;
    if (!vmm_is_canonical(va) || (va & (VMM_PAGE_SIZE - 1)) != 0 ||
        (pa & (VMM_PAGE_SIZE - 1)) != 0)
        return -2;

    uint64_t *pt = NULL;
    int rc = descend(v, va, flags, 1, &pt);
    if (rc != 0)
        return rc; /* -1 alloc failure, -3 huge page in the way */

    uint64_t *entry = &pt[vmm_index(va, 1)];
    if ((*entry & VMM_PRESENT) != 0)
        return -3;
    /* PAT_PDE (bit 12) in a 4 KiB PTE would corrupt the address. */
    *entry = vmm_pte_encode(pa, (flags & ~VMM_PAT_PDE) | VMM_PRESENT);
    return 0;
}

int vmm_map_2m(vmm_t *v, uint64_t va, uint64_t pa, uint64_t flags)
{
    if (!valid_vmm(v))
        return -1;
    if (!vmm_is_canonical(va) ||
        (va & (VMM_HUGE_PAGE_SIZE - 1)) != 0 ||
        (pa & (VMM_HUGE_PAGE_SIZE - 1)) != 0)
        return -2;

    uint64_t *pd = NULL;
    int rc = descend(v, va, flags, 2, &pd);
    if (rc != 0)
        return rc;

    uint64_t *entry = &pd[vmm_index(va, 2)];
    if ((*entry & VMM_PRESENT) != 0)
        return -3; /* huge page or a PT already lives here */
    /* PAT_PTE (bit 7) is the PS bit here; PAT for 2 MiB is bit 12. */
    *entry = vmm_pte_encode(pa, flags | VMM_PRESENT | VMM_HUGE);
    return 0;
}

int vmm_walk(const vmm_t *v, uint64_t va, uint64_t *pte_out,
             int *level_out)
{
    if (v == NULL || v->phys_to_virt == NULL || !vmm_is_canonical(va))
        return -1;

    uint64_t table_phys = v->pml4_phys;
    for (int level = 4; level >= 1; level--) {
        uint64_t *table = table_ptr(v, table_phys);
        if (table == NULL)
            return -1;
        uint64_t entry = table[vmm_index(va, level)];
        if ((entry & VMM_PRESENT) == 0)
            return -1;
        if (level == 1 || (level < 4 && (entry & VMM_HUGE) != 0)) {
            if (pte_out != NULL)
                *pte_out = entry;
            if (level_out != NULL)
                *level_out = level;
            return 0;
        }
        table_phys = entry & VMM_ADDR_MASK;
    }
    return -1; /* unreachable */
}

/* Leaf entry even when not PRESENT (mprotect PROT_NONE keeps
 * USER set with PRESENT clear). -1 when truly unmapped. */
int vmm_walk_leaf(const vmm_t *v, uint64_t va, uint64_t *pte_out)
{
    if (v == NULL || v->phys_to_virt == NULL || !vmm_is_canonical(va))
        return -1;
    uint64_t table_phys = v->pml4_phys;
    for (int level = 4; level >= 1; level--) {
        uint64_t *table = table_ptr(v, table_phys);
        if (table == NULL)
            return -1;
        uint64_t entry = table[vmm_index(va, level)];
        if (level == 1) {
            if (entry == 0)
                return -1;
            if (pte_out != NULL)
                *pte_out = entry;
            return 0;
        }
        if ((entry & VMM_PRESENT) == 0 || (entry & VMM_HUGE) != 0)
            return -1;
        table_phys = entry & VMM_ADDR_MASK;
    }
    return -1;
}

int vmm_unmap(vmm_t *v, uint64_t va, uint64_t *old_pa_out)
{
    if (!valid_vmm(v) || !vmm_is_canonical(va))
        return -1;

    uint64_t table_phys = v->pml4_phys;
    for (int level = 4; level >= 1; level--) {
        uint64_t *table = table_ptr(v, table_phys);
        if (table == NULL)
            return -1;
        uint64_t *entry = &table[vmm_index(va, level)];
        if ((*entry & VMM_PRESENT) == 0)
            return -1;
        if (level == 1 || (level < 4 && (*entry & VMM_HUGE) != 0)) {
            if (old_pa_out != NULL) {
                /* Mask off the in-page bits, including PAT_PDE. */
                uint64_t page = (level == 1) ? VMM_PAGE_SIZE
                                             : (1ULL << (12 + 9 * (level - 1)));
                *old_pa_out = *entry & VMM_ADDR_MASK & ~(page - 1);
            }
            *entry = 0;
            return 0;
        }
        table_phys = *entry & VMM_ADDR_MASK;
    }
    return -1; /* unreachable */
}

int vmm_translate(const vmm_t *v, uint64_t va, uint64_t *pa_out)
{
    if (pa_out == NULL)
        return -1;
    uint64_t entry = 0;
    int level = 0;
    if (vmm_walk(v, va, &entry, &level) != 0)
        return -1;
    uint64_t page = 1ULL << (12 + 9 * (level - 1));
    *pa_out = (entry & VMM_ADDR_MASK & ~(page - 1)) | (va & (page - 1));
    return 0;
}

int vmm_protect(vmm_t *v, uint64_t va, uint64_t flags)
{
    if (!valid_vmm(v) || !vmm_is_canonical(va))
        return -1;
    uint64_t table_phys = v->pml4_phys;
    for (int level = 4; level >= 1; level--) {
        uint64_t *table = table_ptr(v, table_phys);
        if (table == NULL)
            return -1;
        uint64_t *entry = &table[vmm_index(va, level)];
        if ((*entry & VMM_PRESENT) == 0 &&
            !(level == 1 && (*entry & VMM_USER) != 0))
            return -1; /* PROT_NONE leaf: USER set, PRESENT clear */
        if (level == 1) {
            uint64_t keep = *entry & (VMM_ADDR_MASK | VMM_PAT_PTE |
                                      VMM_WT | VMM_CD);
            *entry = keep | (flags & (VMM_PRESENT | VMM_WRITE |
                                      VMM_USER | VMM_NX));
            return 0;
        }
        if (level < 4 && (*entry & VMM_HUGE) != 0)
            return -3; /* huge leaf: not split by protect */
        table_phys = *entry & VMM_ADDR_MASK;
    }
    return -1;
}
