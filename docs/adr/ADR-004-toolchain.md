# ADR-004 — Toolchain clang/lld, niente gnu-efi

Decisione: clang cross (`x86_64-pc-win32-coff` per UEFI, `x86_64-unknown-elf` per il kernel) + lld/lld-link; header UEFI minimi scritti da noi; nessuna dipendenza terza nel codice di boot/kernel.

Motivo: un solo compilatore, niente sysroot da mantenere, licenze pulite, controllo totale. Costo: dichiariamo a mano i protocolli UEFI usati (verificati contro la specifica e in QEMU).

Stato: implementato in M0/M1.
