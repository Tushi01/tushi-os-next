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
- Primitive basate sul tick: lettura del tempo trascorso in tick e
  sleep in millisecondi/tick (attesa con `hlt` tra un tick e
  l'altro, non busy-wait puro).
- Il tick e' la base per lo scheduler di M3; in M2 non c'e' ancora
  preemption ne' context switch: il timer conta e sveglia gli
  sleep, nient'altro.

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
