/* Ring-3 processes (M3). See process.h. */
#include <stddef.h>
#include "process.h"
#include "kernel.h"
#include "hal.h"
#include "log.h"
#include "serial.h"
#include "tushi/syscall.h"

#define PAGE 4096ULL
#define USER_STACK_TOP 0x00007FFFFFFFE000ULL
#define USER_STACK_PAGES 4u

_Noreturn void enter_user(uint64_t rip, uint64_t rsp, uint64_t arg);

static process_t g_procs[TASK_MAX];

static int proc_track(process_t *p, uint64_t pa)
{
    if (p->frame_count >= PROCESS_MAX_FRAMES)
        return -1;
    p->frames[p->frame_count++] = pa;
    return 0;
}

/* vmm callbacks for a process address space: intermediate tables
 * are tracked so reap can free them (M2 left them allocated; M3
 * processes must not leak). */
static void *proc_p2v(uint64_t pa, void *ctx)
{
    (void)ctx;
    return phys_ptr(pa);
}
static uint64_t proc_alloc_table(void *ctx)
{
    process_t *p = ctx;
    uint64_t pa = frame_alloc_zero();
    if (!pa || proc_track(p, pa) != 0) {
        if (pa)
            frame_free(pa);
        return 0;
    }
    return pa;
}

/* Minimal ELF64 loader: PT_LOAD segments into user space with W^X.
 * Rejects anything outside canonical user space, W+X segments,
 * overlapping pages and truncated images. */
typedef struct __attribute__((packed)) {
    uint8_t ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} elf64_ehdr_t;
typedef struct __attribute__((packed)) {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
} elf64_phdr_t;

static int load_elf(process_t *p, vmm_t *v, const uint8_t *elf,
                    uint64_t size, uint64_t *entry_out)
{
    if (size < sizeof(elf64_ehdr_t))
        return -1;
    const elf64_ehdr_t *eh = (const elf64_ehdr_t *)elf;
    if (eh->ident[0] != 0x7f || eh->ident[1] != 'E' ||
        eh->ident[2] != 'L' || eh->ident[3] != 'F' ||
        eh->ident[4] != 2 /* 64-bit */ || eh->ident[5] != 1 /* LE */ ||
        eh->type != 2 /* ET_EXEC */ || eh->machine != 0x3e /* x86-64 */ ||
        eh->phentsize != sizeof(elf64_phdr_t) || eh->phnum == 0 ||
        eh->phnum > 16)
        return -1;
    if (eh->phoff > size ||
        (uint64_t)eh->phnum * sizeof(elf64_phdr_t) > size - eh->phoff)
        return -1;
    if (!tushi_user_range_ok(eh->entry, 1))
        return -1;

    int entry_exec = 0;
    for (int i = 0; i < eh->phnum; i++) {
        const elf64_phdr_t *ph =
            (const elf64_phdr_t *)(elf + eh->phoff +
                                   (uint64_t)i * sizeof(elf64_phdr_t));
        if (ph->type != 1) /* PT_LOAD */
            continue;
        if (ph->memsz == 0)
            continue; /* never map a page for an empty segment:
                       * its vaddr may point into the kernel half */
        if (ph->filesz > ph->memsz || ph->offset > size ||
            ph->filesz > size - ph->offset)
            return -1;
        if (!tushi_user_range_ok(ph->vaddr, ph->memsz))
            return -1;
        if ((ph->flags & 2) && (ph->flags & 1))
            return -1; /* W+X segment: refused */
        if (ph->memsz > 64 * PAGE)
            return -1; /* M3 embedded programs are small */
        uint64_t va = ph->vaddr & ~(PAGE - 1);
        uint64_t end = (ph->vaddr + ph->memsz + PAGE - 1) & ~(PAGE - 1);
        uint64_t pte_flags = VMM_PRESENT | VMM_USER;
        if (ph->flags & 2)
            pte_flags |= VMM_WRITE;
        if (!(ph->flags & 1))
            pte_flags |= VMM_NX;
        for (; va < end; va += PAGE) {
            if (va >= TUSHI_USER_LIMIT)
                return -1; /* page outside user half: refused */
            uint64_t pa = frame_alloc_zero();
            if (!pa || proc_track(p, pa) != 0) {
                if (pa)
                    frame_free(pa);
                return -1;
            }
            if (vmm_map(v, va, pa, pte_flags) != 0)
                return -1; /* overlapping segments refused */
            /* Copy the file bytes that land in this page. */
            uint64_t page_lo = va, page_hi = va + PAGE;
            uint64_t seg_lo = ph->vaddr, seg_hi = ph->vaddr + ph->filesz;
            uint64_t lo = page_lo > seg_lo ? page_lo : seg_lo;
            uint64_t hi = page_hi < seg_hi ? page_hi : seg_hi;
            if (hi > lo)
                memcpy((uint8_t *)phys_ptr(pa) + (lo - page_lo),
                       elf + ph->offset + (lo - seg_lo),
                       (size_t)(hi - lo));
        }
        if ((ph->flags & 1) && eh->entry >= ph->vaddr &&
            eh->entry < ph->vaddr + ph->filesz)
            entry_exec = 1;
    }
    if (!entry_exec)
        return -1;
    *entry_out = eh->entry;
    return 0;
}

int process_create(const uint8_t *elf, uint64_t elf_size, uint64_t arg,
                   const char *name)
{
    process_t *p = NULL;
    uint64_t flags = hal_read_rflags();
    hal_cli();
    for (int i = 0; i < TASK_MAX; i++) {
        if (!g_procs[i].task) {
            p = &g_procs[i];
            memset(p, 0, sizeof(*p));
            p->task = (task_t *)(uintptr_t)1; /* reserve the slot */
            break;
        }
    }
    if (flags & (1ULL << 9))
        hal_sti();
    if (!p)
        return -TUSHI_ENOMEM;

    task_t *t = task_alloc(name, PRIO_NORMAL);
    if (!t)
        return -TUSHI_ENOMEM;
    p->task = t;
    t->is_user = 1;
    t->proc = p;
    p->arg = arg;

    uint64_t pml4 = frame_alloc_zero();
    if (!pml4 || proc_track(p, pml4) != 0)
        goto fail;
    p->pml4_phys = pml4;
    /* Share the kernel half: copy PML4[256..511]. Intermediate
     * tables below are shared, so later kernel mappings (task
     * stacks, heap) are visible in this address space too. */
    {
        uint64_t *dst = phys_ptr(pml4);
        uint64_t *src = phys_ptr(kernel_pml4_phys());
        for (int i = 256; i < 512; i++)
            dst[i] = src[i];
    }
    vmm_t v;
    v.pml4_phys = pml4;
    v.phys_to_virt = proc_p2v;
    v.alloc_frame = proc_alloc_table;
    v.ctx = p;

    if (load_elf(p, &v, elf, elf_size, &p->entry) != 0) {
        t->state = TASK_ZOMBIE;
        t->exit_code = -1;
        int code;
        task_wait(t->id, &code);
        return -TUSHI_EINVAL;
    }

    /* User stack with an unmapped guard page below. */
    for (uint32_t i = 0; i < USER_STACK_PAGES; i++) {
        uint64_t va = USER_STACK_TOP - (uint64_t)(i + 1) * PAGE;
        uint64_t pa = frame_alloc_zero();
        if (!pa || proc_track(p, pa) != 0) {
            if (pa)
                frame_free(pa);
            goto fail;
        }
        if (vmm_map(&v, va, pa,
                    VMM_PRESENT | VMM_USER | VMM_WRITE | VMM_NX) != 0)
            goto fail;
    }
    p->user_stack_top = USER_STACK_TOP - 8; /* _start sees rsp%16==8 */
    t->pml4_phys = pml4;
    task_start(t);
    klog(LOG_INFO, "proc", "created %s pid=%u entry=%x",
         t->name, (uint64_t)t->id, p->entry);
    return t->id;

fail:
    /* Never ran: reap through the normal zombie path so frame and
     * stack accounting is identical to a process that exited. */
    t->state = TASK_ZOMBIE;
    t->exit_code = -1;
    {
        int code;
        task_wait(t->id, &code); /* frees kernel stack + slot */
    }
    return -TUSHI_ENOMEM;
}

_Noreturn void process_enter_current(void)
{
    task_t *t = task_current();
    process_t *p = t->proc;
    klog(LOG_INFO, "proc", "entering ring3 %s pid=%u",
         t->name, (uint64_t)t->id);
    enter_user(p->entry, p->user_stack_top, p->arg);
}

void process_reap(task_t *t)
{
    process_t *p = t->proc;
    if (!p)
        return;
    for (int i = 0; i < p->frame_count; i++)
        frame_free(p->frames[i]);
    memset(p, 0, sizeof(*p));
    t->proc = NULL;
}

/* ---------------- user pointer validation ---------------- */

static int user_pages_ok(uint64_t addr, uint64_t len, int need_write)
{
    if (!tushi_user_range_ok(addr, len))
        return 0;
    if (len == 0)
        return 1;
    task_t *t = task_current();
    if (!t->is_user)
        return 0;
    vmm_t v;
    v.pml4_phys = t->pml4_phys;
    v.phys_to_virt = proc_p2v;
    v.alloc_frame = proc_alloc_table;
    v.ctx = t->proc;
    uint64_t va = addr & ~(PAGE - 1);
    uint64_t end = (addr + len + PAGE - 1) & ~(PAGE - 1);
    for (; va < end; va += PAGE) {
        uint64_t pte = 0;
        if (vmm_walk(&v, va, &pte, NULL) != 0)
            return 0;
        if (!(pte & VMM_USER))
            return 0;
        if (need_write && !(pte & VMM_WRITE))
            return 0;
    }
    return 1;
}

int user_range_writable(uint64_t addr, uint64_t len)
{
    return user_pages_ok(addr, len, 1);
}

int copy_from_user(void *dst, uint64_t user_src, uint64_t len)
{
    if (!user_pages_ok(user_src, len, 0))
        return -TUSHI_EFAULT;
    memcpy(dst, (const void *)(uintptr_t)user_src, (size_t)len);
    return 0;
}

int copy_to_user(uint64_t user_dst, const void *src, uint64_t len)
{
    if (!user_pages_ok(user_dst, len, 1))
        return -TUSHI_EFAULT;
    memcpy((void *)(uintptr_t)user_dst, src, (size_t)len);
    return 0;
}

/* ---------------- user fault termination ---------------- */

int handle_user_exception(regs_t *r)
{
    if ((r->cs & 3) != 3)
        return 0;
    task_t *t = task_current();
    uint64_t cr2 = (r->int_no == 14) ? hal_read_cr2() : 0;
    klog(LOG_WARN, "proc",
         "user fault %s pid=%u vec=%u err=%x rip=%x cr2=%x: terminated",
         t->name, (uint64_t)t->id, r->int_no, r->err_code, r->rip, cr2);
    serial_puts("USER-FAULT pid=");
    {
        char buf[12];
        int i = 0;
        uint64_t v = (uint64_t)t->id;
        if (!v)
            serial_putc('0');
        while (v) {
            buf[i++] = (char)('0' + v % 10);
            v /= 10;
        }
        while (i)
            serial_putc(buf[--i]);
    }
    serial_puts("\n");
    task_exit(100 + (int)r->int_no);
}
