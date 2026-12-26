/* Interrupt Descriptor Table, exception/IRQ dispatch.
 *
 * Vectors 0-31 are CPU exceptions, 32-47 are PIC IRQ0-15 (after
 * pic_remap()), 48-255 are not present. Every gate is an interrupt
 * gate (IF cleared on entry) targeting the kernel code segment;
 * #DF (vector 8) runs on IST1 so a stack-corrupting fault still gets
 * a known-good stack. The asm stubs in isr.S build a regs_t frame and
 * call isr_dispatch(). */
#ifndef TUSHI_ARCH_X86_64_IDT_H
#define TUSHI_ARCH_X86_64_IDT_H

#include <stdint.h>
#include <stddef.h>

/* Register frame built by the isr.S stubs. Field order is the stack
 * layout: r15 at offset 0 (lowest address), then the stub-pushed
 * int_no/err_code, then the CPU-pushed iretq frame. Do not reorder
 * without updating isr.S. */
typedef struct {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t int_no, err_code;
    uint64_t rip, cs, rflags, rsp, ss;
} regs_t;

_Static_assert(offsetof(regs_t, r15) == 0, "regs_t: r15 must be at 0");
_Static_assert(offsetof(regs_t, int_no) == 15 * 8, "regs_t: int_no offset");
_Static_assert(offsetof(regs_t, rip) == 17 * 8, "regs_t: rip offset");
_Static_assert(sizeof(regs_t) == 22 * 8, "regs_t size");

/* Set by cpu_enable_protections when CR4.SMAP is live.
 * Gates every stac/clac: the instructions #UD without SMAP
 * support in CPUID. Defined in idt.c so host tests linking
 * idt.c need no kernel random module. */
extern int g_smap_enabled;

/* One 16-byte IDT gate descriptor. */
typedef struct __attribute__((packed)) {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist;       /* IST index 0-7, 0 = use current stack */
    uint8_t type_attr; /* P | DPL | type; 0x8E = present interrupt gate */
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t reserved;
} idt_gate;

_Static_assert(sizeof(idt_gate) == 16, "idt_gate must be 16 bytes");

typedef void (*irq_handler_t)(regs_t *r);

/* Encode one gate descriptor. Pure function, host-testable. */
void idt_encode_gate(idt_gate *g, uint64_t handler, uint16_t selector,
                     uint8_t ist, uint8_t type_attr);

/* Build the 256-entry IDT (vectors 0-66 and 255 wired to the
 * isr.S stubs, the rest not present) and lidt. Does not sti and
 * does not touch the PIC: the caller orders the rest. */
void idt_init(void);

/* lidt the already-built IDT (AP bring-up: same gates, own CPU). */
void idt_load(void);

/* Register a handler for a vector >= 48 (LAPIC timer, IPIs).
 * EOI is sent by the dispatcher (except spurious 255). */
void vector_register(uint8_t vector, irq_handler_t fn);

/* Open/close a legacy IRQ line in whichever mode is active
 * (PIC mask bit, or I/O APIC redirection entry). Drivers use
 * these, never pic_mask/pic_unmask directly. IRQ0 is the PIT:
 * in APIC mode its entry deliberately stays masked (the tick is
 * the LAPIC timer). */
void irq_unmask(uint8_t irq);
void irq_mask(uint8_t irq);

/* EOI for the timer IRQ from inside sched_tick, either mode. */
void irq_eoi_tick(void);

/* Register a handler for PIC IRQ `irq` (0-15), replacing any previous
 * one. Passing NULL unregisters. The handler runs with IF=0; EOI is
 * sent by the dispatcher after it returns. */
void irq_register(uint8_t irq, irq_handler_t fn);

/* Called by the isr.S common stub with a pointer to the frame.
 * Exceptions: #BP is logged and resumed, everything else is fatal.
 * IRQs: spurious IRQ7/15 are dropped, otherwise the registered
 * handler (if any) runs and the PIC gets its EOI. */
void isr_dispatch(regs_t *r);

#endif /* TUSHI_ARCH_X86_64_IDT_H */
