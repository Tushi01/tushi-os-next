# Boot — dettagli (M1, aggiornato M2/M10/M11)

Stato attuale: bootloader UEFI proprio con slot kernel A/B
(`\kernel.elf` / `\kernelb.elf`), `\tushi.cfg` strict `slot=a|b`
= slot committato, **trial boot** `\trial.cfg` con contatore
tentativi persistito prima del jump e rollback automatico dopo 3
boot non confermati (ADR-011), recovery all'altro slot se quello
scelto e' assente/invalido/**non firmato**: ogni slot richiede la
firma detached Ed25519 (`\kernel.sig`/`\kernelb.sig`) verificata
dal bootloader. Gate self-test `\SELFTEST` solo su immagini
live/test. Il kernel e' linkato higher-half a
`0xFFFFFFFF80000000` (M2, ADR-006) e caricato fisicamente a 1 MiB.
Secure Boot provato in OVMF con chiavi TEST snakeoil
(`scripts/secure-boot-test.sh`); hardware reale NOT TESTED.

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
- Secure Boot: provato in QEMU/OVMF secboot+SMM con chiave TEST
  snakeoil (firmato boota, non firmato Access Denied); produzione
  e hardware reale NOT TESTED, vedi SECURITY.md.
