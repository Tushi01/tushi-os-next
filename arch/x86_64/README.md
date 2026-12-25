# arch/x86_64/

Stato: **M2 in corso** — codice scritto e compilato con i flag kernel
(freestanding, `-Wall -Wextra -Werror`), integrazione nel boot e test
in QEMU a cura del coordinatore: finché non girano, nessuna feature è
dichiarata funzionante end-to-end.

Contenuto:

- `hal.h` — HAL header-only: port I/O, cli/sti/hlt/pause, rdtsc/cpuid,
  CR0/CR2/CR3/CR4, invlpg, rdmsr/wrmsr, rflags; costanti MSR EFER/PAT.
- `gdt.h`/`gdt.c` — GDT flat (kernel/user code+data) e TSS con rsp0 e
  IST1, `lgdt` + reload CS via far return + `ltr`. I segmenti user
  (DPL 3) sono preparati ma **non usati**: niente ring 3 in M2.
- `idt.h`/`idt.c`/`isr.S` — IDT 256 gate, stub asm per vettori 0–47
  (eccezioni CPU + IRQ PIC), frame `regs_t`, dispatch: `#BP`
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
- Segmenti user presenti in GDT ma nessun codice ring 3, niente
  syscall.
- Timer: solo PIT; niente HPET/APIC timer, niente calibrazione TSC.

Vedi `ROADMAP.md` e `ARCHITECTURE.md` nella root del repo.
