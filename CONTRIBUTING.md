# Contributing — Tushi OS NEXT

## Regole

- Niente fake OS, niente placeholder spacciati per feature.
- Mai dichiarare funzionante cio' che non e' implementato e testato;
  etichette oneste (IMPLEMENTATO+TESTATO / NON TESTATO / PIANIFICATO).
- Incrementi piccoli, bootabili, con test. Commit piccoli per step.
- Nessun codice terzo senza revisione di licenza e dipendenze.
- Operazioni distruttive su dischi host: vietate senza approvazione
  esplicita; si lavora su immagini virtuali in `build/`.

## Coding standard (breve)

- C11 freestanding per kernel/bootloader; asm solo dove serve.
- `-Wall -Wextra -Werror`; niente warning soppressi senza commento.
- Nomi `snake_case`, tipi fissi (`uint64_t` ecc.), niente magic number
  senza nome.
- Ogni subsystem: interfaccia definita, responsabilita' documentata,
  gestione errori esplicita, limiti noti scritti.
- Logica pura separata dall'I/O quando possibile, cosi' e' testabile
  su host (vedi `boot/elf.h`, `kernel/memmap.h`, `kernel/fb.h`).
- Documentazione insieme al codice; roadmap sincronizzata.
