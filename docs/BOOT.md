# Boot — dettagli M1

Vedi ARCHITECTURE.md per il flusso. Note implementative:

- Il kernel e' linkato a indirizzo fisico/virtuale 1 MiB
  (`kernel/kernel.ld`); il bootloader alloca l'intero span fisico dei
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
  Recovery environment vero: M10.
- Secure Boot: NOT TESTED (OVMF senza enforcement in questa config).
