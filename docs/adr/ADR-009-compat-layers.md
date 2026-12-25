# ADR-009 — Layer di compatibilita' Linux/Windows

Stato: accettata e implementata in prima forma (M6, 2026-12-25).

## Contesto

La compatibilita' Windows/Linux e' priorita' architetturale dal
giorno uno, ma le claim devono seguire app reali testate.

## Decisione

- **Linux**: traduzione syscall x86-64 nel dispatcher kernel
  (kernel/syscall.c), errori errno reali, ENOSYS onesto per tutto
  il resto. Solo ELF statici; niente ld.so finche' non reale.
- **Windows**: PE32+ loader nel kernel (relocazioni DIR64, import
  resolution, IAT patching) + **kernel32.dll nostra** clean-room
  in `compat/windows/`, caricata da `/lib/kernel32.dll`, che
  chiama le syscall native. DllMain non chiamato, dichiarato.
- Implementazioni pulite da specifiche ABI pubbliche: nessun
  codice copiato da Impossible OS, Wine, Linux o Windows.
- Tabelle di copertura (docs/COMPAT-*.md) aggiornate solo dai
  test: SUPPORTATA+TESTATA solo per API esercitate da app nominate.

## Conseguenze

Prima prova reale: `linux_hello` statico nostdlib e `win_hello`
PE console senza CRT, entrambi da TushiFS in QEMU con exit code
verificati. Binari con libc/CRT veri, dynamic linking, thread,
segnali/SEH: NOT TESTED finche' non girano davvero.
