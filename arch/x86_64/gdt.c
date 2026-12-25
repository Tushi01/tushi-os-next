/* GDT + TSS construction and loading. See gdt.h. */
#include "gdt.h"

/* Entries: null, kernel code, kernel data, user data, user code,
 * TSS low, TSS high (base bits 63:32). */
static gdt_entry g_gdt[7] __attribute__((aligned(16)));
static tss_t g_tss __attribute__((aligned(16)));

struct __attribute__((packed)) gdtr {
    uint16_t limit;
    uint64_t base;
};

void gdt_encode(gdt_entry *e, uint64_t base, uint32_t limit,
                uint8_t access, uint8_t flags)
{
    e->limit_low = (uint16_t)(limit & 0xFFFFu);
    e->base_low = (uint16_t)(base & 0xFFFFu);
    e->base_mid = (uint8_t)((base >> 16) & 0xFFu);
    e->access = access;
    e->granularity = (uint8_t)(((flags & 0xFu) << 4) |
                               ((limit >> 16) & 0xFu));
    e->base_high = (uint8_t)((base >> 24) & 0xFFu);
}

void gdt_set_rsp0(uint64_t rsp0)
{
    g_tss.rsp[0] = rsp0;
}

void gdt_set_ist1(uint64_t ist1_top)
{
    g_tss.ist[0] = ist1_top;
}

void gdt_init(uint64_t rsp0, uint64_t ist1_top)
{
    /* Zero the TSS first so every reserved field and unused stack
     * pointer is 0, as the architecture requires. */
    uint8_t *tss_bytes = (uint8_t *)&g_tss;
    for (unsigned i = 0; i < sizeof(g_tss); i++)
        tss_bytes[i] = 0;
    g_tss.rsp[0] = rsp0;
    g_tss.ist[0] = ist1_top;
    g_tss.iomap_base = (uint16_t)sizeof(g_tss); /* no I/O bitmap */

    /* Flat segments: base 0, limit 0xFFFFF with 4 KiB granularity.
     * Access: P=1, S=1, code 0xA (exec/read), data 0x2 (read/write);
     * DPL 0 for kernel (0x9x), DPL 3 for user (0xFx).
     * Flags: code G|L = 0xA (64-bit), data G|DB = 0xC.
     * User data precedes user code so SYSRET selector arithmetic
     * (STAR MSR) works when syscalls arrive. */
    gdt_encode(&g_gdt[0], 0, 0, 0x00, 0x0);            /* null */
    gdt_encode(&g_gdt[1], 0, 0xFFFFF, 0x9A, 0xA);      /* kernel CS */
    gdt_encode(&g_gdt[2], 0, 0xFFFFF, 0x92, 0xC);      /* kernel DS */
    gdt_encode(&g_gdt[3], 0, 0xFFFFF, 0xF2, 0xC);      /* user DS */
    gdt_encode(&g_gdt[4], 0, 0xFFFFF, 0xFA, 0xA);      /* user CS */

    /* TSS descriptor: 16 bytes, type 0x89 (present, available 64-bit
     * TSS), limit = sizeof(tss) - 1, no granularity flags. */
    uint64_t tss_base = (uint64_t)(uintptr_t)&g_tss;
    gdt_encode(&g_gdt[5], tss_base, (uint32_t)sizeof(g_tss) - 1, 0x89, 0x0);
    uint64_t *tss_high = (uint64_t *)(uintptr_t)&g_gdt[6];
    *tss_high = tss_base >> 32;

    struct gdtr gdtr = {
        .limit = (uint16_t)(sizeof(g_gdt) - 1),
        .base = (uint64_t)(uintptr_t)&g_gdt[0],
    };

    /* Load the GDT, reload CS with a far return (the only way to load
     * CS in long mode), point every data segment at the kernel DS,
     * then load the task register. Interrupts must be off or the IDT
     * must already use GDT_KERNEL_CS; the caller guarantees this. */
    __asm__ volatile(
        "lgdt %0\n\t"
        "pushq %1\n\t"
        "leaq 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n\t"
        "1:\n\t"
        "movw %w2, %%ds\n\t"
        "movw %w2, %%es\n\t"
        "movw %w2, %%ss\n\t"
        "movw %w2, %%fs\n\t"
        "movw %w2, %%gs\n\t"
        "ltr %w3\n\t"
        :
        : "m"(gdtr), "r"((uint64_t)GDT_KERNEL_CS),
          "r"((uint16_t)GDT_KERNEL_DS), "r"((uint16_t)GDT_TSS)
        : "rax", "memory");
}
