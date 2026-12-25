# Boot — dettagli (M1, aggiornato M2/M10)

Stato attuale: bootloader UEFI proprio con slot kernel A/B
(`\kernel.elf` / `\kernelb.elf`, selezione `\tushi.cfg` strict
`slot=a|b`, recovery automatica all'altro slot se quello scelto e'
assente/invalido come ELF; niente trial-boot counter: un kernel valido
che panica dopo il salto non viene marcato cattivo, audit M11 F3).
Il kernel e' linkato higher-half a `0xFFFFFFFF80000000` (M2,
ADR-006) e caricato fisicamente a 1 MiB: i PT_LOAD portano indirizzi
fisici di caricamento, l'entry virtuale e' tradotta dal bootloader.
Secure Boot NOT TESTED, bootloader non firmato.

Vedi ARCHITECTURE.md per il flusso. Note implementative:

- (M1, storico) Il kernel era linkato a 1 MiB; da M2 e' higher-half
  (vedi sopra). Il bootloader alloca l'intero span fisico dei
  PT_LOAD (buchi inclusi, arrotondato a pagina) con
  `AllocatePages(EfiAllocateAddress, EfiLoaderCode)`. Se quel range e'
  gia' occupato da firmware/pool, il boot fallisce in modo controllato:
  niente fallback in M1 (limite noto su firmware diversi da OVMF).
- Limite dichiarato: i permessi per-segmento (W^X) non sono applicati
  dal bootloader perche' UEFI identity-mappa la memoria; li applica il
  kernel con le proprie page table in M2.
- Stack kernel: 64 KiB `EfiLoaderData`; il bootloader salta (jmp, non
  call) con RSP allineato a 16 byte, cosi' la call a kernel_main
  rispetta l'ABI System V. Interrupt mascherati subito dopo
  ExitBootServices. Niente guard page sullo stack in M1.
- Boot-info e memory map vivono in pool `EfiLoaderData`: sopravvivono
  a ExitBootServices; il kernel deve copiarli prima di riusare quelle
  pagine (M2).
- Recovery: kernel assente/corrotto -> `TUSHI-NEXT-ERROR <codice>` su
  COM1 + messaggio su console UEFI + halt. Nessun salto nel vuoto.
  Recovery M10: fallback slot A/B (vedi stato attuale sopra).
- Secure Boot: NOT TESTED (OVMF senza enforcement in questa config).
