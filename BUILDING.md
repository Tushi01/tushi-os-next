# Building — Tushi OS NEXT

## Dipendenze host

- `clang` + `lld` (cross x86-64, target `x86_64-pc-win32-coff` per il
  bootloader UEFI e `x86_64-unknown-elf` per il kernel; ADR-004)
- `make`, `python3`
- `mtools` (immagine ESP FAT)
- `qemu-system-x86_64` + OVMF (boot test e `make run`)
- `nasm`/`gdb`: opzionali (asm attuale in sintassi GNU via clang)

Ubuntu/Debian:

```sh
sudo apt-get update
sudo apt-get install -y clang lld make python3 mtools qemu-system-x86 ovmf nasm gdb
```

Nota per questa VM di sviluppo: i pacchetti installati via apt sono
**effimeri** (possono sparire a un riavvio/rebuild della VM); reinstallarli
con il comando sopra. Il repo non dipende da nulla fuori da `build/`.

## Comandi

```sh
make            # build/BOOTX64.EFI + build/kernel.elf + build/esp.img
make test-host  # unit test host
make test-boot  # boot test QEMU (marker + screendump + negativi)
make test       # entrambi
make run        # QEMU interattivo, seriale su stdio, Ctrl-A X per uscire
make clean
```

Build da un comando (non bit-riproducibile: PE e FAT portano timestamp), warning aggressivi
(`-Wall -Wextra -Werror`). Nessuna dipendenza terza nel codice M0/M1:
header UEFI e font scritti da noi.

## Debug

Seriale COM1 e' il canale di log primario (115200 8N1). Per GDB:
aggiungere `-s -S` a QEMU e collegarsi a `build/kernel.elf` (simboli
presenti, niente strip).
