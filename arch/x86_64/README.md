# arch/x86_64/

Stato: **IMPLEMENTATO + TESTATO** in QEMU (M2, usato da M3 in poi:
ring 3, syscall, IRQ driver). Il testo sotto descrive il contenuto
M2; da M11 fase 4: APIC LAPIC+IOAPIC con fallback PIC+PIT, SMP
con AP reali e scheduler sul BSP (ADR-012, docs/INTERRUPTS.md).

Contenuto:

- `hal.h` — HAL header-only: port I/O, cli/sti/hlt/pause, rdtsc/cpuid,
  CR0/CR2/CR3/CR4, invlpg, rdmsr/wrmsr, rflags; costanti MSR EFER/PAT.
- `gdt.h`/`gdt.c` — GDT flat (kernel/user code+data) e TSS con rsp0 e
  IST1, `lgdt` + reload CS via far return + `ltr`. I segmenti user
  (DPL 3) sono preparati ma **non usati**: niente ring 3 in M2.
- `idt.h`/`idt.c`/`isr.S` — IDT 256 gate, stub asm per vettori
  0–66 e 255 (eccezioni, IRQ legacy, timer LAPIC, IPI), frame
  `regs_t`, dispatch: `#BP`
  riprendibile, altre eccezioni fatali (log + panic nel kernel),
  IRQ con handler registrati via `irq_register()` e gestione spurious
  IRQ7/IRQ15. `#DF` gira su IST1.
- `pic.h`/`pic.c` — doppio 8259 remappato su vettori 0x20/0x28,
  maschere iniziali note (solo cascade aperta), EOI/mask/unmask,
  rilevamento spurious via ISR.
- `pit.h`/`pit.c` — PIT 8254 canale 0, mode 3, tick di sistema su
  IRQ0 con contatore a 64 bit.

Limiti dichiarati M2:

- Interrupt controller: **PIC 8259, non APIC** (niente local APIC /
  IOAPIC, niente MSI).
- **SMP no**: un solo core, niente strutture per-CPU.
- Segmenti user usati da M3 (ring 3 + syscall SYSCALL/SYSRET).
- Timer: solo PIT; niente HPET/APIC timer, niente calibrazione TSC.

Vedi `ROADMAP.md` e `ARCHITECTURE.md` nella root del repo.
