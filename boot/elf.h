/* Minimal ELF64 validation/parsing shared by the bootloader and host tests.
 * Pure logic, no I/O: the caller supplies the file image in memory. */
#ifndef TUSHI_BOOT_ELF_H
#define TUSHI_BOOT_ELF_H

#include <stdint.h>
#include <stddef.h>

#define ELF_PT_LOAD 1u
#define ELF_MACHINE_X86_64 62u

typedef struct {
    uint8_t ident[16];
    uint16_t type;
    uint16_t machine;
    uint32_t version;
    uint64_t entry;
    uint64_t phoff;
    uint64_t shoff;
    uint32_t flags;
    uint16_t ehsize;
    uint16_t phentsize;
    uint16_t phnum;
    uint16_t shentsize;
    uint16_t shnum;
    uint16_t shstrndx;
} elf64_ehdr;

typedef struct {
    uint32_t type;
    uint32_t flags;
    uint64_t offset;
    uint64_t vaddr;
    uint64_t paddr;
    uint64_t filesz;
    uint64_t memsz;
    uint64_t align;
} elf64_phdr;

enum elf_result {
    ELF_OK = 0,
    ELF_ERR_TOO_SMALL,
    ELF_ERR_MAGIC,
    ELF_ERR_CLASS,
    ELF_ERR_ENDIAN,
    ELF_ERR_MACHINE,
    ELF_ERR_PHDR_RANGE,
    ELF_ERR_SEGMENT_RANGE,
    ELF_ERR_NO_LOAD,
    ELF_ERR_BAD_SEGMENT
};

static inline const elf64_phdr *elf64_phdr_at(const uint8_t *img, uint16_t i)
{
    const elf64_ehdr *eh = (const elf64_ehdr *)img;
    return (const elf64_phdr *)(img + eh->phoff + (uint64_t)i * eh->phentsize);
}

/* Validate an ELF64 x86-64 executable image. On ELF_OK, *entry_out is the
 * entry point virtual address, *entry_phys_out its physical address
 * (segments may be linked higher-half: vaddr != paddr, M2), and
 * [load_lo, load_hi) is the physical span of PT_LOAD segments. */
static inline enum elf_result elf64_validate_ex(const uint8_t *img, size_t size,
                                             uint64_t *entry_out,
                                             uint64_t *entry_phys_out,
                                             uint64_t *load_lo,
                                             uint64_t *load_hi);

static inline enum elf_result elf64_validate(const uint8_t *img, size_t size,
                                             uint64_t *entry_out,
                                             uint64_t *load_lo,
                                             uint64_t *load_hi)
{
    return elf64_validate_ex(img, size, entry_out, NULL, load_lo, load_hi);
}

static inline enum elf_result elf64_validate_ex(const uint8_t *img, size_t size,
                                             uint64_t *entry_out,
                                             uint64_t *entry_phys_out,
                                             uint64_t *load_lo,
                                             uint64_t *load_hi)
{
    if (size < sizeof(elf64_ehdr)) return ELF_ERR_TOO_SMALL;
    const elf64_ehdr *eh = (const elf64_ehdr *)img;
    if (eh->ident[0] != 0x7f || eh->ident[1] != 'E' ||
        eh->ident[2] != 'L' || eh->ident[3] != 'F')
        return ELF_ERR_MAGIC;
    if (eh->ident[4] != 2) return ELF_ERR_CLASS;   /* ELFCLASS64 */
    if (eh->ident[5] != 1) return ELF_ERR_ENDIAN;  /* little endian */
    if (eh->machine != ELF_MACHINE_X86_64) return ELF_ERR_MACHINE;
    if (eh->type != 2) return ELF_ERR_BAD_SEGMENT; /* ET_EXEC only */
    if (eh->phnum == 0xffff) return ELF_ERR_PHDR_RANGE; /* PN_XNUM unsupported */
    if (eh->phentsize < sizeof(elf64_phdr) || eh->phnum == 0)
        return ELF_ERR_PHDR_RANGE;
    /* phoff + phnum*phentsize must fit, without overflow. */
    if (eh->phoff > size) return ELF_ERR_PHDR_RANGE;
    uint64_t ph_bytes = (uint64_t)eh->phnum * eh->phentsize;
    if (ph_bytes > size - eh->phoff) return ELF_ERR_PHDR_RANGE;

    uint64_t lo = UINT64_MAX, hi = 0;
    int loads = 0;
    int entry_ok = 0;
    for (uint16_t i = 0; i < eh->phnum; i++) {
        const elf64_phdr *ph =
            (const elf64_phdr *)(img + eh->phoff + (uint64_t)i * eh->phentsize);
        if (ph->type != ELF_PT_LOAD) continue;
        if (ph->memsz < ph->filesz) return ELF_ERR_BAD_SEGMENT;
        if (ph->offset > size || ph->filesz > size - ph->offset)
            return ELF_ERR_SEGMENT_RANGE;
        if (ph->paddr + ph->memsz < ph->paddr) return ELF_ERR_BAD_SEGMENT;
        if (ph->memsz == 0) continue;
        if (ph->paddr < 0x100000) return ELF_ERR_BAD_SEGMENT; /* below 1 MiB */
        /* vaddr/paddr must be congruent modulo page size so the kernel
         * can map the segment at its linked VA over the loaded PA. */
        if ((ph->vaddr & 0xfffULL) != (ph->paddr & 0xfffULL))
            return ELF_ERR_BAD_SEGMENT;
        if (ph->vaddr + ph->memsz < ph->vaddr) return ELF_ERR_BAD_SEGMENT;
        /* Entry must sit inside file-backed bytes of an executable load
         * (virtual range; record the matching physical address). */
        if ((ph->flags & 1u) && eh->entry >= ph->vaddr &&
            eh->entry < ph->vaddr + ph->filesz) {
            entry_ok = 1;
            if (entry_phys_out)
                *entry_phys_out = ph->paddr + (eh->entry - ph->vaddr);
        }
        /* Reject overlapping PT_LOAD segments, physical and virtual. */
        for (uint16_t j = 0; j < i; j++) {
            const elf64_phdr *q = elf64_phdr_at(img, j);
            if (q->type != ELF_PT_LOAD || q->memsz == 0) continue;
            if (ph->paddr < q->paddr + q->memsz &&
                q->paddr < ph->paddr + ph->memsz)
                return ELF_ERR_BAD_SEGMENT;
            if (ph->vaddr < q->vaddr + q->memsz &&
                q->vaddr < ph->vaddr + ph->memsz)
                return ELF_ERR_BAD_SEGMENT;
        }
        loads++;
        if (ph->paddr < lo) lo = ph->paddr;
        if (ph->paddr + ph->memsz > hi) hi = ph->paddr + ph->memsz;
    }
    if (loads == 0) return ELF_ERR_NO_LOAD;
    if (!entry_ok) return ELF_ERR_BAD_SEGMENT;
    if (hi - lo > 256ULL * 1024 * 1024) return ELF_ERR_BAD_SEGMENT;
    if (entry_out) *entry_out = eh->entry;
    if (load_lo) *load_lo = lo;
    if (load_hi) *load_hi = hi;
    return ELF_OK;
}

#endif
