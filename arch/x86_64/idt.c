/* IDT construction and interrupt dispatch. See idt.h. */
#include "idt.h"
#include "gdt.h"
#include "hal.h"
#include "pic.h"

/* Implemented by the kernel (kernel/): structured exception logging
 * and the fatal-exception path. fatal=0 only for #BP. */
extern void klog_exception(regs_t *r, int fatal);
extern _Noreturn void panic_exception(regs_t *r);
/* M3: ring-3 fault termination (kernel/process.c). */
extern int handle_user_exception(regs_t *r);

/* Stub entry points from isr.S, one per vector 0-47. */
#define ISR_EXTERN(n) extern void isr##n(void);
ISR_EXTERN(0)  ISR_EXTERN(1)  ISR_EXTERN(2)  ISR_EXTERN(3)
ISR_EXTERN(4)  ISR_EXTERN(5)  ISR_EXTERN(6)  ISR_EXTERN(7)
ISR_EXTERN(8)  ISR_EXTERN(9)  ISR_EXTERN(10) ISR_EXTERN(11)
ISR_EXTERN(12) ISR_EXTERN(13) ISR_EXTERN(14) ISR_EXTERN(15)
ISR_EXTERN(16) ISR_EXTERN(17) ISR_EXTERN(18) ISR_EXTERN(19)
ISR_EXTERN(20) ISR_EXTERN(21) ISR_EXTERN(22) ISR_EXTERN(23)
ISR_EXTERN(24) ISR_EXTERN(25) ISR_EXTERN(26) ISR_EXTERN(27)
ISR_EXTERN(28) ISR_EXTERN(29) ISR_EXTERN(30) ISR_EXTERN(31)
ISR_EXTERN(32) ISR_EXTERN(33) ISR_EXTERN(34) ISR_EXTERN(35)
ISR_EXTERN(36) ISR_EXTERN(37) ISR_EXTERN(38) ISR_EXTERN(39)
ISR_EXTERN(40) ISR_EXTERN(41) ISR_EXTERN(42) ISR_EXTERN(43)
ISR_EXTERN(44) ISR_EXTERN(45) ISR_EXTERN(46) ISR_EXTERN(47)
#undef ISR_EXTERN

static void (*const g_stubs[48])(void) = {
    isr0,  isr1,  isr2,  isr3,  isr4,  isr5,  isr6,  isr7,
    isr8,  isr9,  isr10, isr11, isr12, isr13, isr14, isr15,
    isr16, isr17, isr18, isr19, isr20, isr21, isr22, isr23,
    isr24, isr25, isr26, isr27, isr28, isr29, isr30, isr31,
    isr32, isr33, isr34, isr35, isr36, isr37, isr38, isr39,
    isr40, isr41, isr42, isr43, isr44, isr45, isr46, isr47,
};

static idt_gate g_idt[256] __attribute__((aligned(16)));
static irq_handler_t g_irq_handlers[16];

struct __attribute__((packed)) idtr {
    uint16_t limit;
    uint64_t base;
};

void idt_encode_gate(idt_gate *g, uint64_t handler, uint16_t selector,
                     uint8_t ist, uint8_t type_attr)
{
    g->offset_low = (uint16_t)(handler & 0xFFFFu);
    g->selector = selector;
    g->ist = (uint8_t)(ist & 0x7u);
    g->type_attr = type_attr;
    g->offset_mid = (uint16_t)((handler >> 16) & 0xFFFFu);
    g->offset_high = (uint32_t)(handler >> 32);
    g->reserved = 0;
}

void idt_init(void)
{
    for (int i = 0; i < 256; i++) {
        if (i < 48) {
            /* Present interrupt gate (0x8E: P=1, DPL=0, type 0xE).
             * #DF gets IST1: if the fault was caused by a bad stack,
             * the handler still starts on a known-good one. */
            uint8_t ist = (i == 8) ? 1 : 0;
            idt_encode_gate(&g_idt[i],
                            (uint64_t)(uintptr_t)g_stubs[i],
                            GDT_KERNEL_CS, ist, 0x8E);
        } else {
            idt_encode_gate(&g_idt[i], 0, 0, 0, 0); /* not present */
        }
    }

    struct idtr idtr = {
        .limit = (uint16_t)(sizeof(g_idt) - 1),
        .base = (uint64_t)(uintptr_t)&g_idt[0],
    };
    __asm__ volatile("lidt %0" : : "m"(idtr) : "memory");
}

void irq_register(uint8_t irq, irq_handler_t fn)
{
    if (irq < 16)
        g_irq_handlers[irq] = fn;
}

void isr_dispatch(regs_t *r)
{
    if (r->int_no < 32) {
        /* Ring-3 fault: terminate only the faulting process (M3).
         * Kernel #BP is resumable; other kernel exceptions fatal. */
        if ((r->cs & 3) == 3 && handle_user_exception(r))
            return;
        if (r->int_no == 3) {
            klog_exception(r, 0);
            return;
        }
        klog_exception(r, 1);
        panic_exception(r);
    }

    if (r->int_no < 48) {
        uint8_t irq = (uint8_t)(r->int_no - 32);

        /* Spurious IRQ7/IRQ15: the PIC raised the line but has no
         * in-service bit for it. Never EOI the PIC that glitched;
         * for IRQ15 the master genuinely has the cascade in service,
         * so it alone gets the EOI. */
        if ((irq == 7 || irq == 15) && pic_is_spurious(irq)) {
            if (irq == 15)
                hal_outb(0x20, 0x20); /* master command port, EOI */
            return;
        }

        if (g_irq_handlers[irq])
            g_irq_handlers[irq](r);
        pic_eoi(irq);
    }
    /* Vectors >= 48 have no gates and cannot reach here. */
}
