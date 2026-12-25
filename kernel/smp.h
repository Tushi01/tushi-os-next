/* SMP bring-up and per-CPU state (M11 fase 4).
 *
 * Model, declared honestly: the BSP runs the scheduler and every
 * process (ring 3 included). APs are brought up for real via
 * INIT/SIPI into long mode on the kernel page tables, load their
 * own GDT/TSS + the shared IDT, enable their local APIC with the
 * calibrated periodic timer, answer IPI ping and TLB-shootdown
 * IPIs, and execute kernel work-queue jobs submitted by the BSP.
 * They are NOT parked fakes: per-CPU timer counters advance in
 * interrupt context and jobs run on the AP that claims them.
 *
 * What is NOT done yet: multi-core scheduling of tasks/processes.
 * That needs per-CPU runqueues, per-CPU syscall stacks (GS-based
 * per-CPU block instead of the RIP-relative single block), and
 * shootdown on every user-mapping change; the shootdown IPI itself
 * exists and is used for kernel unmaps. Until then processes are
 * pinned to the BSP by construction, which is also why no user
 * TLB can go stale on an AP. */
#ifndef TUSHI_KERNEL_SMP_H
#define TUSHI_KERNEL_SMP_H

#include <stdint.h>
#include "acpi.h"

#define SMP_MAX_CPUS ((int)ACPI_MAX_CPUS)

typedef struct {
    uint32_t apic_id;
    volatile uint32_t online;     /* 1 once the AP runs kernel code */
    volatile uint64_t timer_ticks; /* LAPIC timer IRQs on this CPU  */
    volatile uint64_t ipi_pings;   /* IPI ping handler entries      */
    volatile uint64_t jobs_done;   /* work-queue jobs executed here */
    volatile uint64_t jobs_result; /* XOR of job results (proof)    */
} percpu_t;

/* Bring up APs listed in MADT (APIC mode only). Call after
 * apic_init_bsp() succeeded, interrupts on, before sched_init.
 * Returns CPUs online (>= 1). Single-CPU / fallback is a clean
 * return of 1 with smp_skip_reason() set, never a hang: each AP
 * has a bounded wait and a failed AP is left offline. */
int smp_init(const acpi_info_t *info);
const char *smp_skip_reason(void);
int smp_online_count(void);
const percpu_t *smp_percpu(int index); /* NULL out of range */
int smp_current_index(void);           /* this CPU, 0 = BSP      */

/* AP local-APIC timer handler body (called from apic.c). */
void smp_ap_timer_tick(void);

/* IPI ping every online AP and wait for the handlers to run.
 * 1 = every AP answered, 0 = no APs / timeout. */
int smp_ipi_ping_test(void);

/* Submit one checksum job per online AP through the work queue
 * and verify each AP executed it (result XOR matches the BSP's
 * own computation). 1 = verified, 0 = no APs / timeout / mismatch. */
int smp_work_test(void);

/* Invalidate `va` on every online AP via IPI and wait for acks.
 * No-op with only the BSP online. Safe to call with interrupts
 * off / locks held: the AP handler takes no locks. */
void smp_tlb_shootdown(uint64_t va);

#endif
