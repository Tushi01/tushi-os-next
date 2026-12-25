# Tushi OS NEXT

Sistema operativo indipendente, scritto da zero: bootloader UEFI proprio,
kernel x86-64 proprio (C + assembly), filesystem nativo TushiFS, stack grafico nativo e — come priorita' architetturale fin dal
primo giorno — layer di compatibilita' per applicazioni Windows (PE32+/
Win32) e Linux (ELF64/POSIX).

Non e' una distribuzione Linux, non usa il kernel Linux, non e' un tema
Windows e non e' una simulazione web.

## Stato reale

| Milestone | Stato |
|---|---|
| M0 — Fondazione (repo, docs, build, CI) | IMPLEMENTATO |
| M1 — Primo boot UEFI in QEMU | IMPLEMENTATO + TESTATO (prove in TESTING.md, screenshot docs/first-boot.png) |
| M2 — Kernel foundation (GDT/IDT/PMM/VMM/heap/timer) | IMPLEMENTATO + TESTATO |
| M3 — Multitasking | IMPLEMENTATO + TESTATO |
| M4 — Storage + TushiFS | IMPLEMENTATO + TESTATO |
| M5 — Userspace + fondamenta compat | IMPLEMENTATO + TESTATO |
| M6 — App Linux/Windows | IMPLEMENTATO + TESTATO (prime app nominate in docs/COMPAT-*.md) |
| M7 — Grafica + Tushi Desktop | IMPLEMENTATO + TESTATO (screenshot docs/m7-desktop.png) |
| M8 — App native | IMPLEMENTATO + TESTATO (screenshot docs/m8-desktop.png) |
| M9 — Hardware + networking | IMPLEMENTATO + TESTATO in QEMU (AHCI, USB UHCI HID, AC97, virtio-net + stack IPv4; HCL docs/HARDWARE.md, screenshot docs/m9-desktop.png) |
| M10 — Release engineering | IMPLEMENTATO + TESTATO in QEMU (immagine GPT/ESP FAT32, installer su disco virtuale, update A/B con rollback/recovery, release candidate locale 0.1.0-rc1; screenshot docs/m10-desktop.png) |

Niente viene dichiarato funzionante se non e' implementato **e** testato.
Dettagli: `ROADMAP.md`. Architettura: `ARCHITECTURE.md`.

## Avvio rapido

```sh
# dipendenze: clang, lld, make, python3, mtools, qemu-system-x86, ovmf
make          # bootloader + kernel + ESP + dischi TushiFS popolati in build/
make test     # unit test host + boot test QEMU
make run      # boot in QEMU, seriale su stdio (Ctrl-A X per uscire)
```

Vedi `BUILDING.md` e `TESTING.md`.

## Licenza

Tushi OS NEXT e' software libero: puoi ridistribuirlo e/o modificarlo
secondo i termini della GNU General Public License versione 3, come
pubblicata dalla Free Software Foundation. Vedi `LICENSE` per il testo
completo. Codice originale del progetto; nessuna dipendenza terza
incorporata (header UEFI, font e driver scritti da noi).
