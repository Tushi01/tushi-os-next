# exec/

Stato: **IMPLEMENTATO + TESTATO** (M5/M6). Parser/validatori puri
ELF64 (`elf64.c`) e PE32+ (`pe32.c`) con host test ostili; loader e
personality nativa/Linux/Windows in `kernel/process.c` +
`kernel/syscall.c`. Dynamic linking rifiutato (ENOEXEC), app terze
NOT TESTED. Dettagli: `docs/USERSPACE.md`, `docs/COMPAT-*.md`.
