# Interrupt ed eccezioni — M2

Stato: **IMPLEMENTATO + TESTATO** (M2, 2026-12-25; prove in
TESTING.md). Design in ADR-006. In M1 gli interrupt restavano
mascherati dopo ExitBootServices: M2 ha introdotto GDT/IDT proprie,
eccezioni gestite e il primo tick.

## GDT

- GDT propria del kernel, caricata al posto di quella lasciata da
  UEFI, con descrittori kernel code/data (ring 0).
- Segmenti user code/data (ring 3) **preparati ma non usati**: in M2
  non esiste user space (arriva in M3). Prepararli ora fissa il
  layout dei selettori, cosi' M3 non deve rinumerare nulla.
- TSS presente, con IST1 dedicato al double fault (#DF): se lo stack
  kernel e' corrotto o esaurito, #DF gira su uno stack separato e
  noto invece di scalare a triple fault e reset silenzioso.
- Stack kernel e stack IST a VA dedicati con guard page non mappata
  sotto (docs/MEMORY.md): l'overflow diventa page fault
  diagnosticabile, e nel caso peggiore #DF su IST1 con dump.

## IDT ed eccezioni

- IDT propria con stub per le eccezioni CPU 0-31.
- Gli stub distinguono le eccezioni con error code (es. #PF, #GP,
  #DF) da quelle senza: lo stack frame passato all'handler C e'
  uniforme, con registri salvati e numero di vettore.
- Handler C con dump dei registri (e, per #PF, indirizzo faultante
  da CR2 ed error code decodificato) su COM1 e framebuffer, nel
  formato di logging strutturato del kernel: un fault deve dire
  dove e perche', non solo fermare la macchina.
- Eccezioni fatali (es. #DF, #GP non recuperabile, #PF nel kernel
  fuori dai casi previsti): dump + halt controllato, mai ritorno a
  uno stato ignoto.
- #BP (breakpoint, `int3`) **riprendibile**: l'handler lo registra e
  ritorna, l'esecuzione prosegue dall'istruzione successiva. Serve
  come test indotto del percorso eccezioni e come aggancio futuro
  per il debug; non e' un debugger.

## PIC 8259 e IRQ

- PIC rimappato: i vettori IRQ sono spostati fuori dal range 0-31
  delle eccezioni CPU (offset standard 32/40 per master/slave), con
  maschere iniziali conservative: solo le linee usate sono smascherate.
- EOI esplicito a fine handler per le IRQ servite.
- IRQ spurious (in particolare IRQ7/IRQ15) riconosciute e ignorate
  senza EOI improprio: un spurious non deve ne' bloccare il PIC ne'
  essere scambiato per un evento dispositivo.
- In M2 l'unica sorgente IRQ attiva e' il timer (PIT). Le altre
  linee restano mascherate finche' un driver non le reclama (M3+).

## PIT e tick

- PIT programmato a 100 Hz: IRQ0 incrementa il contatore di tick
  del kernel (10 ms per tick).
- In M2 il tick e' solo un contatore (`pit_ticks`): il self-test
  attende 30 tick con `hlt` tra un IRQ e l'altro. Una primitiva
  sleep vera arriva con lo scheduler M3.
- Il tick e' la base per lo scheduler di M3; in M2 non c'e' ancora
  preemption ne' context switch.

## Limiti onesti (M2)

- Niente APIC (local/IOAPIC) e niente SMP in M2: scelta
  smallest-complete di ADR-006. Il PIC rimappato basta per un core e
  un timer; APIC arriva con SMP e i suoi test dedicati. Nessun
  claim SMP finche' non gira in QEMU con `-smp`.
- Niente IRQ sharing: una linea, un handler. La condivisione (e la
  sua semantica di "non era mio") arriva se e quando un bus la
  richiedera'.
- Driver IRQ da M3 in poi: tastiera PS/2, storage e rete non sono
  in M2; qui esistono solo le fondamenta (IDT, PIC, EOI, spurious)
  e il timer come primo consumatore reale.
- Segmenti user preparati ma mai eseguiti: ring 3, syscall e
  separazione kernel/user sono M3, NOT TESTED in M2 perche' non
  esistono ancora.
- Precisione del PIT: 100 Hz nominali in QEMU; deriva e calibrazione
  su hardware reale NOT TESTED.

## APIC, SMP e fallback (M11 fase 4)

Stato: **IMPLEMENTATO + TESTATO in QEMU** (`-smp 1` e `-smp 4`,
boot test permanenti). Hardware reale **NOT TESTED**. Design in
ADR-012.

- Boot iniziale sempre PIC+PIT: serve ai self-test M2 e come base
  di calibrazione. Dopo il parse ACPI, `apic_init_bsp()` legge il
  MADT (CPU/APIC ID, IOAPIC, override IRQ con polarita'/trigger),
  mappa LAPIC+IOAPIC, programma le redirection entry legacy
  IRQ0-15 sugli stessi vettori 32-47, calibra il timer LAPIC
  contro il PIT (20 tick) e commuta in modo atomico (`cli`):
  PIC mascherati, LINT0 mascherato (fino allo switch resta ExtINT
  cosi' il PIT continua a tickare durante la calibrazione),
  timer LAPIC periodico a 100 Hz sul vettore 64.
- In modo APIC il tick e' il timer LAPIC del BSP; l'IRQ0 PIT resta
  programmato nell'IOAPIC ma mascherato. Tastiera/mouse PS/2 e
  seriale passano dall'IOAPIC tramite `irq_unmask()/irq_mask()`,
  l'astrazione unica usata dai driver. I dischi (virtio/AHCI/NVMe)
  restano polling: nessun IRQ disco da instradare, dichiarato.
- Fallback dichiarato `APIC-FALLBACK reason=... pic-pit` se: MADT
  o IOAPIC assenti, BSP non nel MADT, CPUID senza APIC, modo
  x2APIC (non supportato), timer LAPIC che non ticka dopo lo
  switch (revert reale a PIC+PIT), o file `\NOAPIC` sulla ESP
  (forzatura per test/recovery). Il desktop deve salire in
  entrambi i modi: entrambi sono test permanenti.
- SMP: AP portati su via INIT/SIPI con trampolino real-mode a
  0x8000 (pagina riservata, identity-map temporanea supervisor RX
  rimossa dopo il bring-up). Ogni AP ha GDT/TSS/stack propri,
  timer LAPIC per-CPU (vettore 64, solo contatore), risponde a
  IPI ping (vettore 65), esegue job da work-queue e ack di TLB
  shootdown (vettore 66, `invlpg` + ack atomico; `kernel_unmap()`
  lo invoca). Prova in boot: `SMP-OK cpus=N ap_timer_ticks=...
  ipi=ok jobs=...`.
- Limite dichiarato: scheduler e processi (anche ring 3) girano
  solo sul BSP. Gli AP eseguono codice kernel reale
  (idle/timer/IPI/work/shootdown) ma non task utente: mancano
  runqueue per-CPU, stack syscall per-CPU e shootdown a ogni
  cambio di mapping utente. E' il prossimo passo SMP, non un
  claim attuale.
- Vettore 255: spurious APIC, nessun EOI.
