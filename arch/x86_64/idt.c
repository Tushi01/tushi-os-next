/* IDT construction and interrupt dispatch. See idt.h. */
#include "idt.h"
#include "gdt.h"
#include "hal.h"
#include "pic.h"
#include "apic.h"

/* Implemented by the kernel (kernel/): structured exception logging
 * and the fatal-exception path. fatal=0 only for #BP. */
extern void klog_exception(regs_t *r, int fatal);
extern _Noreturn void panic_exception(regs_t *r);
/* M3: ring-3 fault termination (kernel/process.c). */
extern int handle_user_exception(regs_t *r);
/* M11 fase 5: Linux signal delivery at the timer IRQ boundary. */
extern int signal_irq_current_pid(void);
extern void signal_irq_deliver(regs_t *r, int pid_before);

/* Stub entry points from isr.S, vectors 0-66 and 255. */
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
ISR_EXTERN(48) ISR_EXTERN(49) ISR_EXTERN(50) ISR_EXTERN(51)
ISR_EXTERN(52) ISR_EXTERN(53) ISR_EXTERN(54) ISR_EXTERN(55)
ISR_EXTERN(56) ISR_EXTERN(57) ISR_EXTERN(58) ISR_EXTERN(59)
ISR_EXTERN(60) ISR_EXTERN(61) ISR_EXTERN(62) ISR_EXTERN(63)
ISR_EXTERN(64) ISR_EXTERN(65) ISR_EXTERN(66) ISR_EXTERN(255)
#undef ISR_EXTERN

static void (*const g_stubs[67])(void) = {
    isr0,  isr1,  isr2,  isr3,  isr4,  isr5,  isr6,  isr7,
    isr8,  isr9,  isr10, isr11, isr12, isr13, isr14, isr15,
    isr16, isr17, isr18, isr19, isr20, isr21, isr22, isr23,
    isr24, isr25, isr26, isr27, isr28, isr29, isr30, isr31,
    isr32, isr33, isr34, isr35, isr36, isr37, isr38, isr39,
    isr40, isr41, isr42, isr43, isr44, isr45, isr46, isr47,
    isr48, isr49, isr50, isr51, isr52, isr53, isr54, isr55,
    isr56, isr57, isr58, isr59, isr60, isr61, isr62, isr63,
    isr64, isr65, isr66,
};

static idt_gate g_idt[256] __attribute__((aligned(16)));
static irq_handler_t g_irq_handlers[16];
static irq_handler_t g_vector_handlers[256];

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

void idt_load(void)
{
    struct idtr idtr = {
        .limit = (uint16_t)(sizeof(g_idt) - 1),
        .base = (uint64_t)(uintptr_t)&g_idt[0],
    };
    __asm__ volatile("lidt %0" : : "m"(idtr) : "memory");
}

void idt_init(void)
{
    for (int i = 0; i < 256; i++) {
        if (i < 67 || i == 255) {
            /* Present interrupt gate (0x8E: P=1, DPL=0, type 0xE).
             * #DF gets IST1: if the fault was caused by a bad stack,
             * the handler still starts on a known-good one. */
            uint8_t ist = (i == 8) ? 1 : 0;
            uint64_t stub = (uint64_t)(uintptr_t)
                (i == 255 ? isr255 : g_stubs[i]);
            idt_encode_gate(&g_idt[i], stub,
                            GDT_KERNEL_CS, ist, 0x8E);
        } else {
            idt_encode_gate(&g_idt[i], 0, 0, 0, 0); /* not present */
        }
    }

    idt_load();
}

void irq_register(uint8_t irq, irq_handler_t fn)
{
    if (irq < 16)
        g_irq_handlers[irq] = fn;
}

void vector_register(uint8_t vector, irq_handler_t fn)
{
    if (vector >= 48)
        g_vector_handlers[vector] = fn;
}

int g_smap_enabled;

void isr_dispatch(regs_t *r)
{
    /* A user task can enter with RFLAGS.AC=1 (popf): close
     * the SMAP window before any handler runs. The asm stub
     * before this only pushes registers on the kernel stack.
     * Syscall entry gets the same via SFMASK. */
    if (g_smap_enabled)
        hal_clac();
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

        /* Spurious IRQ7/IRQ15 (PIC mode only): the PIC raised the
         * line but has no in-service bit for it. Never EOI the PIC
         * that glitched; for IRQ15 the master genuinely has the
         * cascade in service, so it alone gets the EOI. */
        if (!apic_active() && (irq == 7 || irq == 15) &&
            pic_is_spurious(irq)) {
            if (irq == 15)
                hal_outb(0x20, 0x20); /* master command port, EOI */
            return;
        }

        int pid_before = irq == 0 ? signal_irq_current_pid() : 0;
        if (g_irq_handlers[irq])
            g_irq_handlers[irq](r);
        if (pid_before)
            signal_irq_deliver(r, pid_before);
        if (apic_active())
            apic_eoi();
        else
            pic_eoi(irq);
        return;
    }

    /* Local APIC vectors (timer, IPIs). The spurious vector must
     * NOT be EOI'd. */
    if (r->int_no == APIC_VECTOR_SPURIOUS)
        return;
    int pid_before = r->int_no == 64 ? signal_irq_current_pid() : 0;
    if (r->int_no < 256 && g_vector_handlers[r->int_no])
        g_vector_handlers[r->int_no](r);
    if (pid_before)
        signal_irq_deliver(r, pid_before);
    if (apic_active())
        apic_eoi();
}
