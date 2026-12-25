/* Local APIC + I/O APIC (M11 fase 4), replacing PIC+PIT when ACPI
 * MADT describes them and calibration succeeds.
 *
 * Interrupt model after a successful apic_init_bsp():
 *  - legacy IRQ0-15 are routed through the I/O APIC (GSI from MADT
 *    interrupt-source overrides, polarity/trigger honoured) to the
 *    same vectors 32-47 the PIC used, delivered to the BSP;
 *  - the 100 Hz system tick comes from the BSP local APIC timer
 *    (vector 64), calibrated against the PIT before the switch;
 *    the PIT IRQ0 entry stays programmed in the I/O APIC but masked;
 *  - the 8259 PICs are fully masked;
 *  - AP local APIC timers (SMP) tick per-CPU counters only: the
 *    scheduler and all processes stay on the BSP (declared limit,
 *    docs/HARDWARE.md), APs run kernel idle/work-queue code.
 *
 * Fallback is a first-class outcome, never a hang: no MADT, no
 * I/O APIC, x2APIC mode, calibration failure, a LAPIC timer that
 * does not tick after the switch, or the \NOAPIC ESP flag all leave
 * (or restore) PIC+PIT and report a reason string for the
 * APIC-FALLBACK marker. */
#ifndef TUSHI_ARCH_X86_64_APIC_H
#define TUSHI_ARCH_X86_64_APIC_H

#include <stdint.h>
#include "acpi.h"

/* Vectors above the legacy IRQ range. */
#define APIC_VECTOR_TIMER    64u /* local APIC timer (per CPU) */
#define APIC_VECTOR_IPI_PING 65u /* SMP IPI ping test          */
#define APIC_VECTOR_TLB      66u /* SMP TLB shootdown          */
#define APIC_VECTOR_SPURIOUS 0xFFu

/* Try to switch BSP interrupts from PIC+PIT to LAPIC+IOAPIC.
 * Call with interrupts on and the PIT ticking (calibration and the
 * post-switch tick verification wait on pit_ticks()). `info` may be
 * NULL (no ACPI). `force_pic` is the \NOAPIC boot flag.
 * Returns 1 when APIC mode is active, 0 on declared fallback. */
int apic_init_bsp(const acpi_info_t *info, int force_pic);

/* Reason string for the last fallback ("none" when active). */
const char *apic_fallback_reason(void);

int apic_active(void);
uint32_t apic_bsp_id(void);      /* BSP local APIC id (APIC mode) */
uint32_t apic_current_id(void);  /* this CPU's local APIC id      */
uint32_t apic_timer_counts(void); /* LAPIC counts per 10 ms tick  */
uint32_t apic_ioapic_count(void);

/* End-of-interrupt on this CPU's local APIC. No-op in PIC mode
 * (callers that must EOI in both modes use irq_eoi_tick()). */
void apic_eoi(void);

/* Enable this AP's local APIC: spurious vector, LINT masked, timer
 * periodic at the calibrated rate on APIC_VECTOR_TIMER. AP entry
 * only; the MMIO window is the one the BSP mapped. */
void apic_init_ap(void);

/* Send a fixed-delivery IPI `vector` to `apic_id`. Waits for the
 * ICR delivery-status bit to clear (bounded). 0 ok, -1 timeout /
 * not in APIC mode. */
int apic_send_ipi(uint32_t apic_id, uint32_t vector);

/* INIT (sipi=0) or Start-up IPI (sipi=1, vector_page = trampoline
 * physical page >> 12) for AP bring-up (kernel/smp.c). */
int apic_send_init_sipi(uint32_t apic_id, int sipi, uint32_t vector_page);

#endif
