# Compatibilita' Linux — copertura (M12 Linux Foundation, verificata)

> Stati aggiornati **dopo** i test QEMU M12 (2026-12-25).
> Tabella syscall completa: docs/LINUX_SYSCALL_STATUS.md;
> stato generale: docs/LINUX_COMPATIBILITY_STATUS.md.
> `SUPPORTATA+TESTATA` = esercitata da un'app nominata qui sotto
> in QEMU. `IMPLEMENTATA NON TESTATA` = codice presente, nessuna
> app l'ha ancora esercitata. `ERRORE ONESTO` = ritorna un errore
> documentato, mai successo finto. `NON IMPLEMENTATA` = `-ENOSYS`.
> Nessuna claim generica: solo le app e le syscall nominate.

## App testate (una per una)

| App | Tipo | Prova |
|-----|------|-------|
| `linux-hello` (`/bin/linux-hello`) | ELF64 statico nostdlib, syscall grezze | Marker `LINUX-HELLO/AUXV-OK/FILE-OK/BRK-OK/MMAPP-OK/ENOSYS-OK/APP-OK`, exit 7 |
| `linux-posix` (`/bin/linux-posix`) | ELF64 statico nostdlib, syscall grezze | Marker `LINUX-SIGNAL/PIPE/SIGPIPE/FORK/SIGSEGV/EINTR/CLONE-FUTEX/DIRENT-MPROTECT/POSIX-APP-OK`, exit 11; 67 check interni, `POSIX-FAIL n` se uno cade |
| `linux-dynamic` (`/bin/linux-dynamic`) | ET_DYN, `PT_INTERP=/lib/ld-tushi.so.1`, linkata a `libtushilinux.so.1` (nostra) | `LD-TUSHI-OK`, `LINUX-DYNAMIC-OK`, exit 12 |
| `linux-m12` (`/bin/linux-m12`) | ELF64 statico nostdlib, syscall grezze | Marker `M12-EXEC-*/FS/PRCTL/MEM/SIGNAL/THREAD/APP-OK`, exit 13; check numerati, `M12-FAIL n` |

Nessun binario con libc vera (glibc/musl) e' stato eseguito:
**musl/glibc NOT TESTED**. L'interp accettato e' solo il nostro
`/lib/ld-tushi.so.1`; un `PT_INTERP` straniero e' rifiutato con
`ENOEXEC` onesto. Static-PIE (`PT_DYNAMIC` senza interp) rifiutato
`ENOEXEC`.

## Riconoscimento e stack

ELF64 x86-64 ET_EXEC/ET_DYN senza nota nativa Tushi = personality
Linux; errori = errno negativo. Stack iniziale SysV con auxv
(`AT_PHDR/PHENT/PHNUM/PAGESZ=4096/ENTRY/UID/EUID/GID/EGID/RANDOM/
BASE/EXECFN`). Per le app dinamiche `AT_BASE` = base di ld-tushi,
`AT_PHDR/AT_ENTRY` quelli del programma principale.

## Dynamic linking (ld-tushi, nostro)

`compat/linux/ld_tushi.c`: si auto-rilocata (RELATIVE), carica le
`DT_NEEDED` da `/lib/<nome>` (niente path con `/`), applica
relocazioni `RELATIVE/GLOB_DAT/JUMP_SLOT` (eager, dichiarato:
niente lazy PLT) / `R_X86_64_64` / `COPY`, lookup simboli lineare
su dynsym (hash SysV), protezioni segmento W^X via mprotect dopo
le relocazioni, salto all'entry con stack originale. Niente TLS
dinamico, IFUNC (`IRELATIVE` = `LD-FAIL` + exit 127), dlopen.
Provato da `linux-dynamic` + `libtushilinux.so.1` (funzione via
PLT, dato esportato via GLOB_DAT, contatore mutato dalla lib).

## Processi, thread, segnali, pipe (fase 5)

- **fork eager-copy dichiarato** (niente COW): copia ricorsiva
  delle page table utente, fd ereditati con offset condiviso
  (open-file refcounted), disposizioni segnali e maschera
  ereditate, pending non ereditati. Fork con framebuffer/shm
  mappati = `ENOSYS` dichiarato.
- **clone thread**: `CLONE_VM|FS|SIGHAND|THREAD|SETTLS|
  PARENT_SETTID|CHILD_SETTID|CHILD_CLEARTID`; stesso address
  space, FS TLS per-thread, clear_tid azzerato + wake futex
  all'uscita (join stile pthread). `CLONE_FILES` = `ENOSYS`
  (fd table copiata, non condivisa). Flag sconosciuti = `ENOSYS`.
- **futex** wait/wake (anche bitset), timeout, `EINTR`; chiave
  (processo, indirizzo): semantica privata dichiarata, wake con
  granularita' 1 tick (10 ms).
- **segnali**: `rt_sigaction/rt_sigprocmask/rt_sigreturn/
  rt_sigpending/rt_sigsuspend`, `kill/tkill/tgkill`, handler con
  siginfo+ucontext (gregset x86-64, RIP modificabile: recovery
  da SIGSEGV provata), restorer di default mappato dal kernel,
  maschera block/pending/unblock, default terminate con stato
  wait `WIFSIGNALED`, fault ring-3 -> SIGSEGV/SIGFPE/SIGILL/
  SIGTRAP. Limiti dichiarati: niente `SA_RESTART` reale (le
  syscall bloccanti ritornano `EINTR`), niente job control
  (stop signal senza handler = `ENOSYS`), SIGKILL/SIGSTOP non
  bloccabili, delivery a ritorno syscall / eccezione / tick IRQ.
- **pipe/pipe2 reali**: ring buffer 8 KiB, read/write bloccanti
  e nonbloccanti, EOF a writers=0, `EPIPE`+SIGPIPE a readers=0,
  write <=4096 atomica, `poll/ppoll` con POLLIN/POLLOUT/HUP/ERR.
- **fd**: slot 0-31 unificati (console/pipe/file), `dup/dup2/
  dup3`, `fcntl` F_DUPFD(_CLOEXEC)/F_GETFD/F_SETFD/F_GETFL/
  F_SETFL (solo O_NONBLOCK cambiabile), `O_APPEND/O_CLOEXEC/
  O_NONBLOCK/O_DIRECTORY/O_EXCL|O_CREAT`; `O_PATH/O_TMPFILE` =
  `ENOSYS`. `fstat` reale per file, FIFO per pipe, char device
  per console. `getdents64` (max 64 entry per listing, dichiarato).
- **mmap** anonima e file-backed privata (copia, niente
  write-back; `MAP_SHARED` = `ENOSYS`), **mprotect** reale
  incl. `PROT_NONE` e ritorno a RW (W+X rifiutata),
  **madvise** DONTNEED reale, **mremap** arena.
- **execve vera (M12)**: rollback su errore, argv/envp/auxv,
  PT_INTERP, CLOEXEC, handler reset/SIG_IGN, caps azzerate,
  de-exec thread con gate clone/fork.
- **cwd/dirfd reali (M12)** con identita inode+generation,
  rename replace in-place, truncate/ftruncate,
  fsync/fdatasync, umask+mode, statx, readlink EINVAL,
  waitid, prctl minimo. Symlink/hardlink: EPERM onesto.

## Tabella syscall (estratto; default = `-ENOSYS`)

| N. | Syscall | Stato | Note |
|----|---------|-------|-------|
| 0/1/3 | read/write/close | SUPPORTATA+TESTATA | console, file, pipe |
| 2/257 | open/openat | SUPPORTATA+TESTATA | dirfd reali + AT_FDCWD, mode/umask |
| 4/5/6/262 | stat/fstat/lstat/newfstatat | SUPPORTATA+TESTATA (fstat) | struct stat 144 B |
| 7/271 | poll/ppoll | SUPPORTATA+TESTATA (poll) | ppoll con sigmask |
| 8 | lseek | SUPPORTATA+TESTATA | pipe = ESPIPE |
| 9/10/11/12 | mmap/mprotect/munmap/brk | SUPPORTATA+TESTATA | vedi sopra |
| 13/14/15/127/130 | rt_sig* | SUPPORTATA+TESTATA | sigsuspend testata linux-m12 |
| 16 | ioctl | SUPPORTATA+TESTATA | TIOCGWINSZ 80x24 su console, FIONREAD; resto ENOTTY |
| 17/18/19/20 | pread/pwrite/readv/writev | SUPPORTATA+TESTATA (pread/pwrite) | readv/writev implementati non testati; fd ostile EBADF, pipe ESPIPE |
| 21/269/439 | access/faccessat/faccessat2 | SUPPORTATA+TESTATA | mode verificato, dirfd |
| 22/293 | pipe/pipe2 | SUPPORTATA+TESTATA | |
| 24 | sched_yield | IMPLEMENTATA NON TESTATA | |
| 32/33/292 | dup/dup2/dup3 | SUPPORTATA+TESTATA | |
| 34 | pause | SUPPORTATA+TESTATA | interrotto da segnale |
| 35/230 | nanosleep/clock_nanosleep | SUPPORTATA+TESTATA | EINTR provato; solo relativo |
| 39/110/186 | getpid/getppid/gettid | SUPPORTATA+TESTATA | getpid = tgid |
| 41 | socket | NON IMPLEMENTATA | ENOSYS provato da linux-posix |
| 56 | clone | SUPPORTATA+TESTATA | thread; senza VM+stack = fork |
| 57/58 | fork/vfork | SUPPORTATA+TESTATA | vfork = fork, padre non sospeso (linux-m12); durante exec EAGAIN |
| 59 | execve | SUPPORTATA+TESTATA | rollback/CLOEXEC/de-exec, linux-m12 |
| 60/231 | exit/exit_group | SUPPORTATA+TESTATA | exit = solo thread |
| 61 | wait4 | SUPPORTATA+TESTATA | stato exit e segnale |
| 62/200/234 | kill/tkill/tgkill | SUPPORTATA+TESTATA (kill) | niente process group (pid<=0 ENOSYS) |
| 63 | uname | SUPPORTATA+TESTATA | `TushiOS`/`x86_64` |
| 72 | fcntl | SUPPORTATA+TESTATA | vedi fd |
| 79/80/81 | getcwd/chdir/fchdir | SUPPORTATA+TESTATA | cwd condivisa tra thread con identita inode+generation, ENOENT se sostituita/rimossa |
| 83/84/87/258/263 | mkdir/rmdir/unlink(+at) | SUPPORTATA+TESTATA | dirfd reali, mode/umask |
| 102/104/105/106/107/108 | get/set uid/gid | IMPLEMENTATA NON TESTATA | setuid root-only |
| 158 | arch_prctl | SUPPORTATA+TESTATA | SET_FS/GET_FS (TLS clone) |
| 202 | futex | SUPPORTATA+TESTATA | wait/wake privati |
| 217 | getdents64 | SUPPORTATA+TESTATA | /bin elencato |
| 218 | set_tid_address | SUPPORTATA+TESTATA | linux-m12 |
| 228 | clock_gettime | SUPPORTATA+TESTATA | realtime da RTC, monotonic da tick |
| 273 | set_robust_list | IMPLEMENTATA NON TESTATA | no-op dichiarato |
| 302 | prlimit64 | SUPPORTATA+TESTATA (get) | limiti reali, set ENOSYS dichiarato |
| 318 | getrandom | SUPPORTATA+TESTATA | **non crittografico**, dichiarato |
| altro | — | NON IMPLEMENTATA | `-ENOSYS` (provato con 999) |

Path relativi/cwd/dirfd TushiFS; niente `/proc`, `/dev`, symlink. Socket
Linux: **non implementati** (lo stack di rete M9 resta nativo).
