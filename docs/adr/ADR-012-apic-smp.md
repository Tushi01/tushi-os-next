# ADR-012 — APIC + SMP con scheduler sul BSP (M11 fase 4)

Stato: accettato e implementato (QEMU `-smp 1`/`-smp 4` testati,
hardware reale NOT TESTED).

## Decisione

1. **Transizione PIC→APIC tardiva e reversibile.** Il kernel parte
   sempre PIC+PIT (self-test M2, calibrazione), poi commuta a
   LAPIC+IOAPIC da MADT con timer LAPIC calibrato contro il PIT.
   Se qualcosa non torna — incluso il timer che non ticka dopo lo
   switch — si torna a PIC+PIT e si dichiara `APIC-FALLBACK`.
   `\NOAPIC` sulla ESP forza il fallback (test + recovery su
   hardware reale). x2APIC: fallback dichiarato.
2. **Vettori legacy invariati (32-47).** L'IOAPIC consegna le IRQ
   ISA sugli stessi vettori del PIC, con override MADT per
   GSI/polarita'/trigger. I driver usano solo
   `irq_unmask()/irq_mask()`; nessuno conosce il modo corrente.
3. **AP reali, scheduler sul BSP.** Gli AP salgono via INIT/SIPI
   (trampolino real-mode temporaneo a 0x8000, rimosso dopo) ed
   eseguono codice kernel: timer per-CPU, IPI ping, work-queue,
   TLB shootdown. Processi e scheduler restano sul BSP finche'
   non esistono runqueue per-CPU, stack syscall per-CPU e
   shootdown sui mapping utente. Dichiarato parziale, provato
   onestamente (`SMP-OK` richiede contatori che avanzano, IPI
   risposte e job completati, non solo AP "online").
4. **Spinlock audit.** Heap/PMM/VMM: spinlock atomici con `cli`
   locale, sicuri tra CPU. Scheduler/driver/syscall: BSP-only per
   costruzione. `kernel_mmio_map`: chiamato solo dal BSP.

## Alternative scartate

- Scheduler multi-core subito: rischio di rompere ring 3/syscall
  senza le strutture per-CPU; rimandato a milestone dedicata.
- AP parcheggiati in HLT senza IPI/work: sarebbe SMP finto.
- Niente fallback PIC: su hardware reale un APIC rotto deve
  degradare, non bloccare il boot.

## Conseguenze

- `SMP-OK`/`SMP-SKIP`/`APIC-OK`/`APIC-FALLBACK` sono marker di
  boot permanenti; `-smp 4` e `\NOAPIC` sono boot test.
- Il prossimo passo SMP (runqueue per-CPU) parte da per-CPU data
  e shootdown gia' esistenti.
