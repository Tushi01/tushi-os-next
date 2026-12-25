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

## Risultati M2 (2026-12-25)

Suite estesa: host test con PMM/VMM/heap/descriptor encoding ed ELF
higher-half; boot test con marker M2 contati esattamente una volta
(`GDT-OK IDT-OK PMM-OK VMM-OK HEAP-OK TIMER-OK TUSHI-NEXT-M2-OK`),
accounting PMM a 128/256/512 MiB, e 5 kernel a fault indotto
(`FAULT_MODE` in kernel/main.c) ciascuno in boot separato con assert
su `FAULT-CR2`/`FAULT-ERR` e panic controllato senza BOOT-OK:
lettura non mappata (CR2 esatto, P=0), scrittura su .rodata (P+W),
esecuzione da heap NX (P+IFETCH), divide-by-zero (#DE), scrittura su
guard page dello stack (CR2 esatto, P=0). Negativi M1 invariati.

Run `make clean && make test` (QEMU/OVMF, VM q35):

- Host: `HOST-TESTS PASS=72 FAIL=0 SKIP=0` (ASan/UBSan)
- Boot: `BOOT-TESTS PASS=35 FAIL=0 SKIP=0`
- Marker 256 MiB: `PMM_TOTAL_PAGES=52517`, `PMM_FREE_PAGES=52217`,
  `TIMER_TICKS=30` (sleep 300 ms a 100 Hz), `TUSHI-NEXT-M2-OK`,
  `TUSHI-NEXT-BOOT-OK` una sola volta
- Screendump M2 verificato a pixel e visivamente: `docs/m2-boot.png`
  (lo screenshot storico M1 `docs/first-boot.png` e' conservato)

## CI

`.github/workflows/ci.yml`: build + host test. Il boot test QEMU in CI
e' **NOT TESTED** finche' una run CI reale non lo esegue verde.

## NOT TESTED (dichiarati)

Hardware reale, Secure Boot, SMP/APIC, user mode (M3), risoluzioni
GOP diverse da quella di default OVMF/QEMU, dischi fisici, boot QEMU
in CI. Vedi ROADMAP per quando arrivano.
