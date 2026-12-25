# Compatibilita' Linux — copertura (M6, verificata)

> Stati aggiornati **dopo** i test QEMU M6 (2026-12-25).
> `SUPPORTATA+TESTATA` = esercitata dall'app testata qui sotto in
> QEMU. `IMPLEMENTATA NON TESTATA` = codice presente, nessuna app
> l'ha ancora esercitata. `ERRORE ONESTO` = ritorna un errore
> documentato, mai successo finto. `NON IMPLEMENTATA` = `-ENOSYS`.

## App testate (una per una, nessuna claim generica)

| App | Tipo | Prova |
|-----|------|-------|
| `linux_hello` (`tests/compat/linux/linux_hello.c`, `/bin/linux-hello`) | ELF64 statico, nostdlib, `_start` proprio, syscall Linux grezze, compilato clang target `x86_64-unknown-linux-gnu` | Marker `LINUX-HELLO/AUXV-OK/FILE-OK/BRK-OK/MMAPP-OK/ENOSYS-OK/APP-OK`, exit code 7, in boot disco QEMU (due boot, persistenza) |

Nessun binario con libc vera (glibc/musl) e' stato eseguito: le
loro startup chiamano syscall non gestite. Dynamic linking
(`PT_INTERP`) rifiutato con `ENOEXEC`: **NOT TESTED**.

## Riconoscimento

ELF64 x86-64 ET_EXEC/ET_DYN senza nota nativa Tushi (PT_NOTE nome
`Tushi`, tipo 1) = personality Linux; syscall tradotte secondo
ABI Linux x86-64 (errori = errno negativo). Stack iniziale SysV
con auxv (`AT_PHDR/PAGESZ=4096/ENTRY/UID/.../RANDOM`).

## Tabella syscall

| N. | Syscall | Stato | Note |
|----|---------|-------|------|
| 0 | read | SUPPORTATA+TESTATA | stdin seriale bloccante + file VFS |
| 1 | write | SUPPORTATA+TESTATA | stdout/stderr seriale + file |
| 2 | open | IMPLEMENTATA NON TESTATA | flag O_CREAT/O_TRUNC/O_APPEND/access mode tradotti |
| 3 | close | SUPPORTATA+TESTATA | std fd = no-op |
| 4 | stat | IMPLEMENTATA NON TESTATA | layout struct stat x86-64 (144 B) |
| 5 | fstat | IMPLEMENTATA NON TESTATA | solo fd 0/1/2; fd file = ENOSYS onesto |
| 8 | lseek | IMPLEMENTATA NON TESTATA | fd file; std = EINVAL |
| 9 | mmap | SUPPORTATA+TESTATA | solo anonima privata; file-backed = ENOSYS; W+X rifiutata |
| 10 | mprotect | ERRORE ONESTO ENOSYS | |
| 11 | munmap | SUPPORTATA+TESTATA | solo regione mmap |
| 12 | brk | SUPPORTATA+TESTATA | grow/shrink a pagine, cap +16 MiB, fallimento = vecchio break |
| 13 | rt_sigaction | NON IMPLEMENTATA | niente segnali |
| 14 | rt_sigprocmask | NON IMPLEMENTATA | |
| 16 | ioctl | ERRORE ONESTO ENOTTY | nessun terminale POSIX |
| 20 | writev | IMPLEMENTATA NON TESTATA | iovec validati, max 64 |
| 21 | access | IMPLEMENTATA NON TESTATA | permessi other-bit |
| 22 | pipe | NON IMPLEMENTATA | |
| 24 | sched_yield | IMPLEMENTATA NON TESTATA | |
| 32/33 | dup/dup2 | NON IMPLEMENTATA | |
| 35 | nanosleep | IMPLEMENTATA NON TESTATA | risoluzione tick 10 ms |
| 39 | getpid | SUPPORTATA+TESTATA | |
| 56/57/59 | clone/fork/execve | NON IMPLEMENTATA | un thread/processo, niente fork |
| 60 | exit | IMPLEMENTATA NON TESTATA | stesso path di exit_group |
| 63 | uname | SUPPORTATA+TESTATA | sysname `TushiOS`, machine `x86_64` |
| 79 | getcwd | IMPLEMENTATA NON TESTATA | sempre `/` |
| 80 | chdir | ERRORE ONESTO ENOSYS | cwd unica `/` |
| 83 | mkdir | IMPLEMENTATA NON TESTATA | permessi parent w+x |
| 87 | unlink | IMPLEMENTATA NON TESTATA | |
| 102/104/107/108 | getgid/getuid/geteuid/getegid | IMPLEMENTATA NON TESTATA | uid del processo |
| 158 | arch_prctl | IMPLEMENTATA NON TESTATA | ARCH_SET_FS/GET_FS reali (MSR FS base per-task) |
| 202 | futex | IMPLEMENTATA NON TESTATA | minimo single-thread: mismatch=EAGAIN, wait=ETIMEDOUT, wake=0 |
| 218 | set_tid_address | IMPLEMENTATA NON TESTATA | ritorna pid |
| 228 | clock_gettime | SUPPORTATA+TESTATA | monotono dai tick PIT 100 Hz |
| 231 | exit_group | SUPPORTATA+TESTATA | exit code propagato a wait |
| 257 | openat | SUPPORTATA+TESTATA | solo AT_FDCWD; altri dirfd = ENOSYS |
| 262 | newfstatat | IMPLEMENTATA NON TESTATA | solo AT_FDCWD |
| 273 | set_robust_list | IMPLEMENTATA NON TESTATA | no-op dichiarato |
| 302 | prlimit64 | ERRORE ONESTO ENOSYS | |
| 318 | getrandom | SUPPORTATA+TESTATA | xorshift da tick/pid: **non crittografico**, dichiarato |
| altro | — | NON IMPLEMENTATA | `-ENOSYS` controllato (provato con 999) |

Path: assoluti TushiFS (`/etc/motd`); niente cwd relativa oltre
AT_FDCWD, niente `/proc`, `/dev`, symlink. ET_DYN con PT_DYNAMIC
(static-PIE) rifiutato ENOEXEC: relocation dinamiche NOT TESTED.
Cap memoria per processo ~16 MiB di frame (4096 pagine, M7).
