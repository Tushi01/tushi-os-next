# ADR-008 — Personality per-processo ed exec da filesystem

Stato: accettata e implementata (M5, 2026-12-25).

## Contesto

M3/M4 eseguivano solo ELF embedded nel kernel. M5 richiede exec
da TushiFS e le fondamenta per app Linux/Windows senza fingere
compatibilita'.

## Decisione

- Ogni task ha una **personality** (nativa/Linux/Windows) nel PCB,
  decisa all'exec dal formato: ELF con nota Tushi = nativo, ELF
  senza nota = Linux, PE32+ = Windows.
- Il dispatcher syscall instrada su personality: Linux traduce
  l'ABI Linux x86-64 sulle stesse primitive VFS/processo; Windows
  usa le syscall native dalla nostra kernel32.dll.
- Parser ELF64/PE32+ puri e separati (`exec/`), testabili su host
  con input ostili; il loader kernel mappa W^X e rifiuta in modo
  controllato (ENOEXEC/EACCES) tutto cio' che non supporta
  (PT_INTERP, TLS PE, DLL diverse da kernel32, W+X).
- Stack iniziale SysV con argv/envp/auxv per ELF; PEB/TEB reali
  con GS base = TEB per PE; FS base per TLS Linux (arch_prctl).
  Lo scheduler switcha i MSR FS/GS base per task; il kernel non
  usa FS/GS, quindi niente swapgs.
- Permessi single-owner con bit "other" per uid != 0 finche' gli
  inode non avranno un uid.

## Conseguenze

Un solo percorso exec per le tre personality; accounting frame
esatto verificato a ogni spawn/reap; limiti dichiarati in
docs/COMPAT-LINUX.md e docs/COMPAT-WINDOWS.md. Dynamic linking,
fork/clone, segnali e SEH restano fuori finche' non implementati
e testati.
