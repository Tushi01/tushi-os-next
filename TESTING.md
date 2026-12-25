# Testing — Tushi OS NEXT

Regole: ogni feature ha una strategia di test; SKIP non e' mai PASS;
un test non eseguito si dichiara NOT TESTED.

## Suite

1. **Host unit test** (`make test-host`, `tests/host/test_main.c`):
   logica pura condivisa con bootloader/kernel — validazione ELF64
   (fixture sintetiche, casi negativi), accounting memory map,
   disegno framebuffer su buffer RAM (gradienti, encoding pixel
   RGBX/BGRX, clipping, testo).
2. **Boot test QEMU** (`make test-boot`, `tests/boot_test.py`):
   - boot positivo da ESP con OVMF: assert sui marker seriali esatti
     (`TUSHI-NEXT-BOOT-OK`, `FB=<w>x<h> STRIDE=...`, `RAM_MIB=...`,
     `RSDP=present`, `MEM_REGIONS=...`), assenza di panic;
   - screendump via monitor QEMU: dimensioni, pixel non-neri,
     colore atteso dell'angolo del gradiente; salva
     `build/first-boot.ppm` (+ PNG se PIL e' disponibile);
   - negativi: `kernel.elf` assente -> `TUSHI-NEXT-ERROR
     kernel-missing`; corrotto -> `kernel-invalid`; in entrambi i casi
     nessun `BOOT-OK` (errore controllato, non crash silenzioso).

## Risultati registrati

Run del 2026-12-25 (QEMU 8.2.2, OVMF 2024.02, VM q35 256 MiB,
`make clean && make test`):

- Host: `HOST-TESTS PASS=26 FAIL=0 SKIP=0` (con ASan/UBSan)
- Boot: `BOOT-TESTS PASS=13 FAIL=0 SKIP=0`
- Marker seriali osservati: `MEM_REGIONS=131`, `RAM_MIB=205`
  (memoria convenzionale libera), `RSDP=present`,
  `FB=1280x800 STRIDE=1280`, `TUSHI-NEXT-BOOT-OK` (una sola volta)
- Negativi: `TUSHI-NEXT-ERROR kernel-missing` e
  `TUSHI-NEXT-ERROR kernel-invalid`, nessun BOOT-OK
- Screendump verificato a pixel e visivamente: `docs/first-boot.png`

Revisione avversaria indipendente eseguita prima della chiusura M1:
trovati e corretti allineamento stack SysV, hazard registri nel salto,
interrupt attivi dopo ExitBootServices, validazione ELF (entry eseguibile,
overlap, paddr minimo, ET_EXEC), validazione framebuffer, falsi positivi
nel boot test (screendump stantio, marker contati, -no-reboot), GUID
SimpleFS/FileInfo errati (0x8e3f invece di 0x8e39) scoperti dal boot test.

## CI

`.github/workflows/ci.yml`: build + host test. Il boot test QEMU in CI
e' **NOT TESTED** finche' una run CI reale non lo esegue verde.

## NOT TESTED (dichiarati)

Hardware reale, Secure Boot, SMP, risoluzioni GOP diverse da quella
di default OVMF/QEMU, dischi fisici. Vedi ROADMAP per quando arrivano.
