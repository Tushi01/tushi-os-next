# Tushi OS NEXT

Sistema operativo indipendente, scritto da zero: bootloader UEFI proprio,
kernel x86-64 proprio (C + assembly), filesystem nativo pianificato
(TushiFS), stack grafico nativo e — come priorita' architetturale fin dal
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
| M3 — Multitasking | PIANIFICATO |
| M4 — Storage + TushiFS | PIANIFICATO |
| M5 — Userspace + fondamenta compat | PIANIFICATO |
| M6 — App Linux/Windows | PIANIFICATO |
| M7 — Grafica + Tushi Desktop | PIANIFICATO |
| M8 — App native | PIANIFICATO |
| M9 — Hardware + networking | PIANIFICATO |
| M10 — Release engineering | PIANIFICATO |

Niente viene dichiarato funzionante se non e' implementato **e** testato.
Dettagli: `ROADMAP.md`. Architettura: `ARCHITECTURE.md`.

## Avvio rapido

```sh
# dipendenze: clang, lld, make, python3, mtools, qemu-system-x86, ovmf
make          # bootloader + kernel + immagine ESP in build/
make test     # unit test host + boot test QEMU
make run      # boot in QEMU, seriale su stdio (Ctrl-A X per uscire)
```

Vedi `BUILDING.md` e `TESTING.md`.

## Licenza

Codice originale del progetto; nessuna dipendenza terza incorporata in
M0/M1 (header UEFI e font bitmap scritti da noi). Licenza da definire
prima di qualsiasi pubblicazione.
