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

## CI

`.github/workflows/ci.yml`: build + host test. Il boot test QEMU in CI
e' **NOT TESTED** finche' una run CI reale non lo esegue verde.

## NOT TESTED (dichiarati)

Hardware reale, Secure Boot, SMP, risoluzioni GOP diverse da quella
di default OVMF/QEMU, dischi fisici. Vedi ROADMAP per quando arrivano.
