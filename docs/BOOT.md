# Boot — dettagli M1

Vedi ARCHITECTURE.md per il flusso. Note implementative:

- Il kernel e' linkato a indirizzo fisico/virtuale 1 MiB
  (`kernel/kernel.ld`); il bootloader alloca esattamente le pagine dei
  PT_LOAD con `AllocatePages(EfiAllocateAddress, EfiLoaderCode)`.
- Limite dichiarato: i permessi per-segmento (W^X) non sono applicati
  dal bootloader perche' UEFI identity-mappa la memoria; li applica il
  kernel con le proprie page table in M2.
- Stack kernel: 64 KiB `EfiLoaderData`, allineato a 16 byte al salto.
- Boot-info e memory map vivono in pool `EfiLoaderData`: sopravvivono
  a ExitBootServices; il kernel deve copiarli prima di riusare quelle
  pagine (M2).
- Recovery: kernel assente/corrotto -> `TUSHI-NEXT-ERROR <codice>` su
  COM1 + messaggio su console UEFI + halt. Nessun salto nel vuoto.
  Recovery environment vero: M10.
- Secure Boot: NOT TESTED (OVMF senza enforcement in questa config).
