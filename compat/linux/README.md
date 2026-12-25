# compat/linux/

Stato: **IMPLEMENTATO + TESTATO** in QEMU (M6, esteso M11 fase 5: vedi docs/COMPAT-*.md e ADR-013) per l'app nominata
`linux_hello`; loader e traduzione syscall in `kernel/process.c` +
`kernel/syscall.c`. Nessun claim generico: tabella verificata in
`docs/COMPAT-LINUX.md`.

Layer di compatibilita' Linux: eseguire binari ELF64 x86-64 statici
traducendo le syscall Linux sull'ABI nativa.

## Pezzi presenti

- `exec/elf64.h` / `exec/elf64.c` — parser/validatore ELF64 puro
  (niente libc, host-testabile): segmenti PT_LOAD, entry, PT_INTERP,
  nota nativa Tushi. Test host: `tests/host/test_elf64.c`.
- `tests/compat/linux/linux_hello.c` (+ `linux_sys.h`, `linux.ld`) —
  binario Linux statico nostdlib a syscall grezze usato come prova
  end-to-end (marker `LINUX-*`, exit code 7).
- `docs/COMPAT-LINUX.md` — tabella di copertura syscall con stati
  onesti e verifica finale dopo i test M6.

## Come si distingue un ELF Linux da uno nativo

Un binario nativo Tushi OS NEXT porta una nota PT_NOTE con nome
`Tushi` e tipo 1. Un ELF64 x86-64 **senza** quella nota e' trattato
come Linux: syscall secondo l'ABI Linux (numeri `rax`, argomenti
`rdi/rsi/rdx/r10/r8/r9`, errno negativi), stack iniziale SysV con
auxv.

## Limiti

- **Niente dynamic linking**: `PT_INTERP` presente => loader rifiuta
  con `ENOEXEC`. Solo binari statici.
- Niente thread/processi Linux (`clone`/`fork`/`execve` => `ENOSYS`),
  niente segnali, niente socket, niente TLS Linux (`arch_prctl`).
- Un binario statico con libc vera chiama syscall di startup non
  ancora gestite: supporto dichiarato solo per le app elencate in
  `docs/COMPAT-LINUX.md`, nessun claim generico.

Vedi `ROADMAP.md`, `ARCHITECTURE.md` e `docs/COMPAT-LINUX.md`.
