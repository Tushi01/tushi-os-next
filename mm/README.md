# mm/

Stato: **M2 in corso** — logica pura implementata e host-testabile, non
ancora integrata nel kernel (integrazione e host test del coordinatore
in arrivo). Nessun accesso hardware, niente asm, nessuna dipendenza da
`kernel/`: i tre moduli compilano sia freestanding
(`clang -target x86_64-unknown-elf -ffreestanding ...`) sia su host
(`gcc -std=c11 -fsanitize=address,undefined`), senza simboli indefiniti
(niente `memset`/`memcpy` impliciti: azzeramenti e poison sono loop
`volatile` propri).

## Moduli

- `pmm.h` / `pmm.c` — physical memory manager a bitmap, frame da 4 KiB
  (bit 1 = usato). Tutti i frame partono usati; il kernel libera le
  regioni utilizzabili dalla memory map UEFI (`pmm_free_region`, align
  inward) e riserva kernel/framebuffer/tabelle (`pmm_reserve_region`,
  align outward). Regioni sovrapposte sono sicure (niente doppio
  conteggio), il frame 0 non viene mai liberato né allocato (0 è il
  sentinella di esaurimento). Allocazione first-fit con `alloc_hint` e
  wrap-around. Invariante: `usable_frames == free_frames + frame
  allocati` (vedi header per le condizioni d'uso).
- `vmm.h` / `vmm.c` — page table x86-64 a 4 livelli con callback
  (`phys_to_virt`, `alloc_frame`): mapping 4 KiB e 2 MiB huge, walk,
  translate, unmap, controllo canonico (sign-extension da bit 47).
  Le entry intermedie nascono `PRESENT|WRITE` (+`USER` se la foglia lo
  richiede, con upgrade di entry esistenti). Un mapping esistente non
  viene mai sovrascritto in silenzio (`-3`). Attenzione al bit 7,
  ambiguo da specifica Intel: PAT in una PTE 4 KiB, PS in una PDE huge
  (dove PAT è il bit 12) — costanti distinte `VMM_PAT_PTE`,
  `VMM_HUGE`, `VMM_PAT_PDE`, documentate in `vmm.h`.
- `heap.h` / `heap.c` — heap free-list su arena fissa: first-fit, split
  dei blocchi, allineamento fino a 4096 (offset di ritorno memorizzato
  nella word prima del puntatore utente), coalescing con entrambi i
  vicini fisici tramite lista libera ordinata per indirizzo, magic
  header verificato a `heap_free` (doppio free e puntatori bogus
  respinti), payload liberato avvelenato con `0xDD`.

## Limiti noti (M2)

- `vmm_unmap` **non libera le tabelle intermedie**: restano allocate e
  riutilizzabili; niente refcounting per ora. Se un'allocazione di
  tabella intermedia fallisce a metà `vmm_map`, le tabelle già create
  restano in piedi per un retry.
- L'heap lavora su **arena fissa**: espanderla mappando nuove pagine
  (e decidere quando) è compito del kernel.
- PMM first-fit a bitmap: niente buddy allocator, niente allocazioni
  contigue multi-frame, niente zone (DMA/normale) per ora.
- Niente TLB flush, caricamento CR3, guard page o permessi W^X qui:
  sono responsabilità del kernel che integra questi moduli.
- Il PMM non distingue frame "riservati" da frame "allocati" nella
  bitmap: liberare con `pmm_free_frame` un frame mai allocato rompe
  l'invariante dichiarata in `pmm.h`.

Vedi `ROADMAP.md` e `ARCHITECTURE.md` nella root del repo.
