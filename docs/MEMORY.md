# Memoria — sottosistema M2

Stato: **IMPLEMENTATO + TESTATO** (M2, 2026-12-25; prove in
TESTING.md). Design in ADR-006. In M1 il kernel girava
identity-mapped con le page table UEFI: M2 ha sostituito quel limite
con page table proprie higher-half.

> Banner post-audit (2026-12-26): questo documento descrive il
> sottosistema M2. Da M3 in poi esistono userspace ring 3 con
> address space per processo, mmap/brk, fork eager senza COW,
> MAP_SHARED file/memfd, ASLR per-exec e APIC/SMP parziale
> (scheduler solo BSP): stato e limiti correnti in
> DEVELOPMENT_STATUS.md, LINUX_SYSCALL_STATUS.md e SECURITY.md.
> I "Limiti onesti (M2)" in fondo sono storici dove indicato.

## Mappa degli indirizzi virtuali

| Regione | Base VA | Dimensione / granularita' | Permessi |
|---|---|---|---|
| (userspace, da M3) | `0x0000000000000000` | fino a `0x00007FFFFFFFFFFF` | — (non mappato in M2) |
| Direct map RAM fisica | `0xFFFF800000000000` | tutta la RAM, pagine 2 MiB | RW+NX |
| Framebuffer GOP | `0xFFFF900000000000` | pagine 2 MiB, PAT write-combining | RW+NX |
| Heap kernel | `0xFFFFA00000000000` | arena fissa 1 MiB, pagine 4 KiB | RW+NX |
| Stack kernel + IST | VA dedicati | pagine 4 KiB + guard page sotto | RW+NX |
| Kernel text | `0xFFFFFFFF80000000` in su | per segmento | RX |
| Kernel rodata | (segue text) | per segmento | R+NX |
| Kernel data/bss | (segue rodata) | per segmento | RW+NX |

Regole generali:

- W^X ovunque: nessuna pagina scrivibile ed eseguibile insieme.
- `EFER.NXE` e `CR0.WP` attivi dal passaggio alle tabelle proprie.
- L'identity mapping esiste solo per la transizione `CR3` e viene
  rimossa prima del marker `M2-OK`: dopo, un puntatore fisico grezzo
  usato come virtuale e' un page fault, non un accesso silenzioso.
- Per accedere alla RAM fisica si usa la direct map (VA = base +
  indirizzo fisico); per il framebuffer la sua finestra dedicata.

## PMM — allocatore di pagine fisiche

- Bitmap con un bit per frame da 4 KiB, costruita dalla memory map
  UEFI ricevuta nel boot-info (ADR-005).
- Allocabili solo le regioni che UEFI dichiara convenzionali libere.
  Esclusioni esplicite, mai allocate dal PMM:
  - il kernel stesso (span fisico dei `PT_LOAD` da 1 MiB);
  - boot-info e buffer memory map (vivono in pool `EfiLoaderData`,
    vedi docs/BOOT.md: vanno copiati o riservati prima di riusare
    quelle pagine);
  - framebuffer GOP e regioni MMIO;
  - regioni riservate, ACPI, runtime services e tutto cio' che non
    e' convenzionale libero.
- Accounting: conteggi di frame totali/liberi/usati mantenuti a ogni
  allocazione e liberazione, esposti per logging e diagnostica.
- Doppio free rilevato: liberare un frame gia' libero (o fuori dalle
  regioni allocabili) e' un errore segnalato, non un no-op
  silenzioso — e' quasi sempre un bug del chiamante.
- Allocazione di pagine singole: in M2 non servono blocchi fisici
  contigui grandi (niente DMA/storage ancora). Buddy allocator
  valutato e rimandato: vedi ADR-006.

## VMM — page table e mappature

- Tabelle proprie a 4 livelli (PML4/PDPT/PD/PT), costruite dal
  kernel; quelle UEFI non vengono riusate.
- Direct map: tutta la RAM fisica a `0xFFFF800000000000` con pagine
  2 MiB (RW+NX). Semplice e compatta; in cambio, dentro la direct
  map non ci sono protezioni fini per-pagina: quelle valgono sulle
  mappature dedicate.
- Kernel mappato per segmento con i permessi della tabella sopra
  (text RX, rodata R+NX, data/bss RW+NX).
- Framebuffer a `0xFFFF900000000000`, pagine 2 MiB, PAT
  write-combining programmato (vedi Limiti: performance non
  misurata).
- Stack kernel e stack IST a VA dedicati, ciascuno con guard page
  non mappata immediatamente sotto: overflow = page fault
  diagnosticabile (docs/INTERRUPTS.md).
- `vmm_unmap` rimuove la mappatura dalla tabella; l'invalidazione
  TLB (`invlpg`) e' obbligo del chiamante, come dichiarato in
  `mm/vmm.h` — rimappare la stessa VA senza `invlpg` usa la
  traduzione stantia.
  sull'indirizzo interessato.
- Limite dichiarato (ancora vero a M20): le tabelle intermedie
  (PDPT/PD/PT) allocate per una mappatura **non vengono liberate**
  all'unmap (`mm/vmm.h`: restano allocate per riuso). Sotto churn
  di address space e' un leak strutturale dichiarato; le tabelle
  contano nel cap 8192 frame privati/processo (32 MiB incluse
  page table, frame MAP_SHARED/shm esclusi).

## Heap kernel

- `kmalloc`/`kfree` sopra un'arena fissa da 1 MiB nella finestra
  heap (`0xFFFFA00000000000`), pre-mappata a pagine 4 KiB in M2:
  oltre l'arena `kmalloc` ritorna NULL (crescita dinamica: M3).
- Free-list con coalescing: blocchi liberi adiacenti vengono fusi,
  per limitare la frammentazione esterna.
- Allineamento: le allocazioni rispettano l'allineamento richiesto
  dal tipo (almeno quello dei puntatori; richieste maggiori vanno
  onorate esplicitamente, non approssimate).
- Statistiche loggate al boot: byte usati/liberi, blocco libero
  piu' grande, conteggi alloc/free (niente picco in M2).
- Pagine heap RW+NX, come tutto cio' che non e' text.

## Limiti onesti (M2, con stato M20)

- Userspace: assente in M2, presente da M3 (ring 3, mmap/brk,
  MAP_FIXED privato in arena/finestra brk, MAP_SHARED file
  max 4 MiB e cap 8 mapping/processo, MAP_SHARED anon ENOSYS,
  hint ignorato, oltre EOF zeri senza SIGBUS, PROT_NONE alloca
  comunque frame). Niente COW/demand paging/swap/overcommit a
  M20: fork copia fisica, fault ring 3 = segnale/terminazione,
  stack main fisso 256 KiB.

- Niente swap e niente overcommit: la RAM fisica e' il limite, e
  l'esaurimento e' un errore esplicito, non un kill silenzioso.
- (Storico M2) Niente user space fino a M3: superato, vedi sopra.
- Niente huge page per l'heap: pagine 4 KiB, per granularita' di
  crescita e protezioni. Le pagine 2 MiB sono per direct map e
  framebuffer.
- PAT write-combining sul framebuffer programmato ma performance
  **non misurata**: nessun claim di velocita' finche' non c'e' un
  benchmark registrato.
- Tabelle intermedie non liberate all'unmap (vedi sopra).
- APIC/SMP: assenti in M2; a M20 APIC e AP bring-up testati in
  QEMU (`-smp 4`, TLB shootdown), scheduler/processi solo BSP
  (single-core effettivo dichiarato).
- Hardware reale: TESTED limitato ASUS X541U (boot UEFI/kernel/
  GOP/RAM, schermata statica); Secure Boot produzione, altre
  quantita' di RAM e risoluzioni GOP su hardware reale NOT
  TESTED (Secure Boot OVMF con chiavi TEST provato in QEMU).
