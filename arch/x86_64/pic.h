/* Legacy dual 8259 PIC (master + slave cascaded on IRQ2).
 *
 * This is the M2 interrupt controller: simple, universally present in
 * QEMU and on PC hardware. The local APIC / IOAPIC replaces it in a
 * later milestone; drivers only see irq_register() either way.
 *
 * After pic_remap() IRQ0-7 land on vectors 0x20-0x27 and IRQ8-15 on
 * 0x28-0x2F, clear of the CPU exception range. Every line starts
 * masked except the cascade (IRQ2); drivers unmask their own line. */
#ifndef TUSHI_ARCH_X86_64_PIC_H
#define TUSHI_ARCH_X86_64_PIC_H

#include <stdint.h>

/* Initialise both PICs: vector offsets 0x20/0x28, cascade wiring,
 * 8086 mode. Final masks: master 0xFB (only cascade IRQ2 open),
 * slave 0xFF (all masked). Previous masks are not preserved. */
void pic_remap(void);

/* Signal end-of-interrupt for `irq` (0-15): slave + master for
 * IRQ8-15, master only for IRQ0-7. */
void pic_eoi(uint8_t irq);

/* Mask (disable) / unmask (enable) one IRQ line, 0-15. */
void pic_mask(uint8_t irq);
void pic_unmask(uint8_t irq);

/* Mask every line on both PICs (APIC takeover). */
void pic_mask_all(void);

/* Spurious-interrupt check for IRQ7 and IRQ15: reads the in-service
 * register via OCW3 and returns 1 if the IRQ bit is not set, meaning
 * the interrupt was spurious and must not be EOI'd on that PIC
 * (for IRQ15 the master still needs its EOI). */
int pic_is_spurious(uint8_t irq);

#endif /* TUSHI_ARCH_X86_64_PIC_H */
