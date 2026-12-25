# Linux application matrix

Solo app nominate effettivamente eseguite in QEMU. Nessuna claim
generica "compatibile Linux". musl/glibc: NOT TESTED (M13).

| App | Tipo | Prova | Exit |
|---|---|---|---|
| linux-hello (`/bin/linux-hello`) | ELF64 statico nostdlib, syscall grezze | LINUX-HELLO/AUXV/FILE/BRK/MMAPP/ENOSYS/APP-OK | 7 |
| linux-posix (`/bin/linux-posix`) | ELF64 statico nostdlib | SIGNAL/PIPE/SIGPIPE/FORK/SIGSEGV/EINTR/CLONE-FUTEX/DIRENT-MPROTECT/POSIX-APP-OK, check interni numerati, POSIX-FAIL n | 11 |
| linux-dynamic (`/bin/linux-dynamic`) | ET_DYN PT_INTERP=/lib/ld-tushi.so.1, DT_NEEDED libtushilinux.so.1 (nostra) | LD-TUSHI-OK, LINUX-DYNAMIC-OK | 12 |
| linux-m12 (`/bin/linux-m12`) | ELF64 statico nostdlib, M12 | M12-EXEC-ROLLBACK/TARGET/EXEC/EXEC-THREAD/DEEXEC/FS/PRCTL/MEM/SIGNAL/THREAD/APP-OK, check numerati, M12-FAIL n | 13 |

Superficie esercitata: tabella in LINUX_SYSCALL_STATUS.md
(colonna Test). Tutto il resto e' IMPLEMENTATA NON TESTATA o
NON IMPLEMENTATA ENOSYS, dichiarato riga per riga.
