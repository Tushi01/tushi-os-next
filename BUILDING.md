# Building — Tushi OS NEXT

## Dipendenze host

- `clang` + `lld` (cross x86-64, target `x86_64-pc-win32-coff` per il
  bootloader UEFI e `x86_64-unknown-elf` per il kernel; ADR-004)
- `make`, `python3`
- `mtools` (immagine ESP FAT)
- `musl-tools` (app musl M13: musl-gcc + libc.so/ld-musl copiati
  da toolchain a build time; assenza = build failure rumoroso
  con istruzioni, mai skip; override `MUSL_CC`/`MUSL_LIBC`)
- `pkg-config`, `gperf`, `unzip`, `curl` (build stack cairo
  track C: fetch pinnato + fontconfig genera fcobjshash.h
  con gperf + font DejaVu da zip; assenza = failure rumoroso)
- `qemu-system-x86_64` + OVMF (boot test e `make run`)
- `nasm`/`gdb`: opzionali (asm attuale in sintassi GNU via clang)

Ubuntu/Debian:

```sh
sudo apt-get update
sudo apt-get install -y clang lld make python3 mtools musl-tools pkg-config gperf unzip curl qemu-system-x86 ovmf nasm gdb
```

Nota per questa VM di sviluppo: i pacchetti installati via apt sono
**effimeri** (possono sparire a un riavvio/rebuild della VM); reinstallarli
con il comando sopra. Il repo non dipende da nulla fuori da `build/`.

## Comandi

```sh
make            # BOOTX64.EFI + kernel.elf + esp.img + dischi TushiFS
make test-host  # unit test host (ASan/UBSan)
make test-boot  # boot test QEMU M1-M10 (marker, screendump, negativi,
                # fault indotti, GUI, compat, installer, update A/B)
make test       # entrambi
make release    # artefatti 0.1.0-rc1 + SHA256SUMS in build/release/
make run        # QEMU interattivo, seriale su stdio, Ctrl-A X per uscire
make clean
```

Build da un comando (non bit-riproducibile: PE e FAT portano timestamp), warning aggressivi
(`-Wall -Wextra -Werror`). Nessuna dipendenza terza nel codice:
header UEFI, font e driver scritti da noi. Dipendenze host complete:
clang, lld, gcc (host test/mkimage), make, python3, mtools,
qemu-system-x86 + ovmf (boot test), python3-pil opzionale per gli
screendump PNG (senza, i PPM restano e lo SKIP e' contato).

## Debug

Seriale COM1 e' il canale di log primario (115200 8N1). Per GDB:
aggiungere `-s -S` a QEMU e collegarsi a `build/kernel.elf` (simboli
presenti, niente strip).
