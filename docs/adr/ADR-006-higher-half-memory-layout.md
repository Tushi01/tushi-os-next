# ADR-006 — Layout memoria higher-half (M2)

Stato: **Accettata e implementata** (2026-12-25, M2). Verifica:
test M2 registrati in TESTING.md.

## Decisione

### Kernel higher-half

- Kernel linkato higher-half a `0xFFFFFFFF80000000` (ultimi 2 GiB
  dello spazio virtuale, modello di codice `mcmodel=kernel`), ma
  caricato fisicamente a 1 MiB come in M1.
- Il bootloader traduce l'entry da indirizzo virtuale a fisico tramite
  i `PT_LOAD` dell'ELF (`p_vaddr` -> `p_paddr`): il salto iniziale
  avviene all'indirizzo fisico, il kernel costruisce le proprie page
  table e passa all'esecuzione higher-half.
- Identita' temporanea (identity mapping) solo per la transizione
  `CR3`: serve a non cadere nel vuoto nell'istante in cui le nuove
  tabelle diventano attive. Viene rimossa prima del marker di
  completamento M2 (`M2-OK`): a regime il kernel non e' raggiungibile
  al suo indirizzo fisico.

### Mappa virtuale kernel

| Regione | Base VA | Granularita' | Note |
|---|---|---|---|
| Direct map RAM fisica | `0xFFFF800000000000` | pagine 2 MiB | tutta la RAM fisica mappata 1:1 con offset |
| Framebuffer GOP | `0xFFFF900000000000` | pagine 2 MiB | PAT write-combining programmato |
| Heap kernel | `0xFFFFA00000000000` | pagine 4 KiB on-demand | arena espansa su richiesta |
| Stack kernel + IST | VA dedicati | pagine 4 KiB | guard page non mappata sotto ciascuno stack |
| Kernel (text/rodata/data/bss) | `0xFFFFFFFF80000000` | per segmento | ultimi 2 GiB, `mcmodel=kernel` |

Dettagli operativi in `docs/MEMORY.md`; eccezioni e interrupt in
`docs/INTERRUPTS.md`.

### Protezioni

- W^X per segmento: text RX, rodata R+NX, data/bss RW+NX. Nessuna
  pagina e' insieme scrivibile ed eseguibile.
- `EFER.NXE` attivo (bit NX rispettato) e `CR0.WP` attivo (ring 0 non
  scrive sulle pagine read-only: un bug nel kernel diventa un fault
  visibile, non corruzione silenziosa).
- Guard page non mappata sotto stack kernel e stack IST: un overflow
  produce un page fault invece di sovrascrivere memoria adiacente.

### Allocatori e tabelle

- PMM (physical memory manager) a bitmap, costruito dalla memory map
  UEFI passata nel boot-info: solo le regioni convenzionali libere
  sono allocabili, con esclusioni esplicite (kernel, boot-info,
  memory map, framebuffer, regioni riservate/firmware).
- VMM (virtual memory manager) proprio a 4 livelli (PML4/PDPT/PD/PT),
  senza dipendere dalle page table lasciate da UEFI.
- Heap kernel: free-list con coalescing dei blocchi adiacenti liberi,
  sopra un'arena a pagine 4 KiB mappate on-demand nella finestra heap.

### Interrupt e timer

- PIC 8259 rimappato (vettori spostati fuori dal range delle
  eccezioni CPU), maschere ed EOI gestiti dal kernel.
- PIT a 100 Hz come sorgente del tick.
- APIC **non** in M2: scelta smallest-complete. APIC e SMP sono
  rimandati a una milestone successiva, con i loro test dedicati.

## Alternative scartate

- **Kernel identity-mapped permanente** (come in M1): semplice, ma
  lascia il kernel nello spazio basso dove dovra' vivere userspace,
  niente separazione pulita kernel/user, W^X per segmento fragile e
  direct map impossibile da distinguere. Andava bene per il primo
  boot, non come fondamenta.
- **`mcmodel=large` / PIE**: `large` paga indirizzamento assoluto a
  64 bit ovunque per una flessibilita' che non serve (il kernel sta
  negli ultimi 2 GiB per costruzione); PIE aggiunge relocazioni a
  runtime nel percorso di boot piu' delicato, senza beneficio finche'
  la posizione fisica di caricamento e' fissa a 1 MiB. `mcmodel=kernel`
  e' il modello standard per questo layout.
- **Buddy allocator ora**: migliore per allocazioni fisiche
  contigue grandi, ma piu' complesso da rendere corretto; la bitmap
  PMM copre i bisogni M2 (pagine singole per tabelle, heap, stack).
  Rivalutare quando driver DMA/storage chiederanno blocchi contigui
  (M4+): la bitmap resta comunque la sorgente di verita' sulle
  esclusioni.
- **APIC ora**: local APIC + IOAPIC portano routing, EOI e
  calibrazione timer propri, e hanno senso insieme a SMP. In M2,
  single-core, il PIC rimappato + PIT 100 Hz e' il minimo completo e
  testabile; introdurre APIC adesso allargherebbe la superficie di
  bug senza un consumatore reale.

## Conseguenze e limiti

- Il bootloader deve conoscere la traduzione VA->PA dell'entry dai
  `PT_LOAD`: contratto boot aggiornato di conseguenza (ADR-005 resta
  il protocollo boot-info; cambia il layout del kernel, non la
  struct).
- Tutto il codice kernel deve usare indirizzi virtuali higher-half
  (o la direct map per la RAM fisica): puntatori fisici grezzi fuori
  dalla direct map sono un bug, e dopo la rimozione dell'identita'
  temporanea diventano fault immediati — voluto.
- Direct map a pagine 2 MiB: semplice e veloce da costruire, ma le
  protezioni fini dentro la RAM fisica non sono esprimibili li';
  valgono le protezioni delle mappature dedicate (kernel, heap,
  stack, framebuffer).
- PAT write-combining sul framebuffer: programmato per non pagare
  scritture uncached sul GOP; performance **non misurata**, nessun
  claim finche' non c'e' un benchmark.
- Niente user space fino a M3, niente swap, niente APIC/SMP in M2:
  limiti dichiarati, non dimenticanze. Dettagli in `docs/MEMORY.md`
  e `docs/INTERRUPTS.md`.
- Hardware reale e Secure Boot restano NOT TESTED: il layout e'
  verificato, quando lo sara', in QEMU/OVMF (vedi TESTING.md).
