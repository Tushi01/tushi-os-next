# Compatibilita' Linux — copertura (M13-M20, audit swarm2 G)

> Stati aggiornati SWARM3 track B git integrato (rebase union) su f905c62 track F curl HTTPS su 350b7e3 hardening su main 6859b6f (=1a91b65 SWARM3 track A timestamp +3 fix CI PR19) su 442e894 WAYLAND2 su main 24cfd08 (CPython/glibc2/tools/M17, 2026-12-26, host 1103/boot 197, M16+audit G+M17+tools+glibc2+CPython+wayland2+timestamps+hardening+curl-https+git+cairo+installer inclusi; HTTPS solo vs peer locale, Internet reale e trasporto git remoto NOT TESTED);
> tabella M13-M20 in docs/DEVELOPMENT_STATUS.md.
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

| musl statiche (8 app) | musl-gcc -static, sorgenti tests/compat/linux/musl/ | MUSL-HELLO/FILEIO/STRESS/TIME-SIGNAL/PROC/PTHREAD/SYSCALL/REVIEW-OK, exit 31-38 |
| musl dinamiche (4 app + static-PIE + interp load_min) | PT_INTERP=/lib/ld-musl-x86_64.so.1 reale, DT_NEEDED libc.so/libmusltest.so, dlopen, TLS; fixture interp-loadmin con load_min=0x20000 (AT_BASE=bias) | MUSL-DYN-*/DLOPEN/STATIC-PIE/INTERP-LOADMIN-OK, exit 41-45,47 |

Dettaglio per app: docs/LINUX_APPLICATION_MATRIX.md. glibc
provata solo per app nominate M19 (exit 51-53 + sed/grep di
sistema), BusyBox/Lua/SQLite M15, Wayland subset M20. PT_INTERP e' un
path VFS generalizzato (ld-tushi, ld-musl, qualsiasi interp
valido): mancante ENOENT, non eseguibile EACCES, malformato
ENOEXEC, negativi provati. Static-PIE ET_DYN gira.

## Riconoscimento e stack

ELF64 x86-64 ET_EXEC/ET_DYN senza nota nativa Tushi = personality
Linux; errori = errno negativo. Stack iniziale SysV con auxv
(`AT_PHDR/PHENT/PHNUM/PAGESZ=4096/ENTRY/UID/EUID/GID/EGID/RANDOM/
BASE/EXECFN/FLAGS/HWCAP vero/CLKTCK=100/SECURE=0`). Per le app
dinamiche `AT_BASE` = load bias dell'interp (0x30000000,
anche con load_min != 0: provato da musl-dyn-loadmin),
`AT_PHDR/AT_ENTRY` quelli del programma principale.
`AT_RANDOM`/`getrandom` sono output del DRBG kernel
(RDSEED/RDRAND se CPUID li dichiara, weak-jitter dichiarato
altrimenti: SECURITY.md).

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
Il vero ld-musl (M13) fa ricerca RUNPATH/default, reloc
RELA/GOT/PLT, GNU hash, TLS dinamico, dlopen, ctor/dtor:
provato dalle app musl dinamiche nominate.

## Processi, thread, segnali, pipe (fase 5)

- **fork eager-copy dichiarato** (niente COW): copia ricorsiva
  delle page table utente, fd ereditati con offset condiviso
  (open-file refcounted), disposizioni segnali e maschera
  ereditate, pending non ereditati. Fork con framebuffer/shm
  mappati = `ENOSYS` dichiarato.
- **clone thread**: `CLONE_VM|FS|FILES|SIGHAND|THREAD|SYSVSEM|
  SETTLS|PARENT_SETTID|CHILD_SETTID|CHILD_CLEARTID|DETACHED`;
  stesso address space, FS TLS per-thread, clear_tid azzerato +
  wake futex all'uscita (join stile pthread), fd table davvero
  condivisa (M13). Shape posix_spawn `CLONE_VM|VFORK` = fork
  eager dichiarato. Flag sconosciuti = `ENOSYS`.
- **futex** wait/wake (anche bitset), timeout, `EINTR`; privati
  chiave (processo, indirizzo) e process-shared senza
  `FUTEX_PRIVATE_FLAG` chiave frame fisico (M16, mutex
  `PTHREAD_PROCESS_SHARED` provato in musl-jobctl), wake con
  granularita' 1 tick (10 ms).
- **segnali**: `rt_sigaction/rt_sigprocmask/rt_sigreturn/
  rt_sigpending/rt_sigsuspend`, `kill/tkill/tgkill`, handler con
  siginfo+ucontext (gregset x86-64, RIP modificabile: recovery
  da SIGSEGV provata), restorer di default mappato dal kernel,
  maschera block/pending/unblock, default terminate con stato
  wait `WIFSIGNALED`, fault ring-3 -> SIGSEGV/SIGFPE/SIGILL/
  SIGTRAP. Limiti dichiarati: niente `SA_RESTART` reale (le
  syscall bloccanti ritornano `EINTR`); job control M16 vero
  (pgid/sid, stop/cont, kill/wait per gruppo, tty fg;
  musl-jobctl exit 54) senza termios/TOSTOP/controlling-tty,
  SIGKILL/SIGSTOP non bloccabili, delivery a ritorno syscall /
  eccezione / tick IRQ.
- **pipe/pipe2 reali**: ring buffer 8 KiB, read/write bloccanti
  e nonbloccanti, EOF a writers=0, `EPIPE`+SIGPIPE a readers=0,
  write <=4096 atomica, `poll/ppoll` con POLLIN/POLLOUT/HUP/ERR.
- **fd**: slot 0-31 unificati (console/pipe/file), `dup/dup2/
  dup3`, `fcntl` F_DUPFD(_CLOEXEC)/F_GETFD/F_SETFD/F_GETFL/
  F_SETFL (solo O_NONBLOCK cambiabile), `O_APPEND/O_CLOEXEC/
  O_NONBLOCK/O_DIRECTORY/O_EXCL|O_CREAT/O_NOCTTY` (no-op esatto:
  nessuna controlling terminal esiste, dichiarato);
  `O_PATH/O_SEARCH` implementato (track D, guidato da GNU
  tar -C: fd FD_FLAG_PATH, fchdir/openat/fstat ok, I/O EBADF,
  semplificazione dichiarata: check read-permission);
  `O_TMPFILE` = `ENOSYS`. Tabella condivisa tra thread
  serializzata da mutex fd per-processo (ordine dichiarato
  fd_mutex -> g_fs_mutex); ogni operazione su oggetto pinna il
  refcount, cosi' close+reuse di un fratello non aliasa mai
  (regressione musl-review: churn 4 thread + fork durante churn
  + leak round). `fstat` reale per file, FIFO per pipe, char
  device per console. `getdents64` (max 64 entry, dichiarato).
- **mmap** anonima e file-backed privata (copia pinata sul
  refcount, niente write-back; `MAP_SHARED` vero su memfd
  (M20) e su file regolare (M16: page cache, writeback
  msync/munmap/exec/exit, shm POSIX; MAP_SHARED anon e MAP_SHARED|FIXED = `ENOSYS`
  dichiarati, MAP_FIXED privato implementato), `MAP_FIXED`/`MAP_FIXED_NOREPLACE` in arena e
  finestra brk (M13; fixed alto non avvelena il bump: plain
  mmap fa hole-search, musl-review), **mprotect** reale incl.
  `PROT_NONE` (W+X rifiutata), **madvise** DONTNEED/FREE reali,
  **mremap** arena con RLIMIT_AS su grow (anche brk).
- **execve vera (M12)**: rollback su errore, argv/envp/auxv,
  PT_INTERP, CLOEXEC, handler reset/SIG_IGN, caps azzerate,
  de-exec thread con gate clone/fork.
- **cwd/dirfd reali (M12)** con identita inode+generation,
  rename replace in-place, truncate/ftruncate,
  fsync/fdatasync, umask+mode, statx, readlink EINVAL,
  waitid, prctl minimo. Symlink veri (M14); hardlink: EPERM onesto.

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
| 16 | ioctl | SUPPORTATA+TESTATA | TIOCGWINSZ 80x24 su console, FIONREAD, TIOCGPGRP/TIOCSPGRP job control M16; TCGETS ENOTTY |
| 17/18/19/20 | pread/pwrite/readv/writev | SUPPORTATA+TESTATA | readv/writev esatti su pipe in musl-review; fd ostile EBADF, pipe ESPIPE |
| 21/269/439 | access/faccessat/faccessat2 | SUPPORTATA+TESTATA | mode verificato, dirfd |
| 22/293 | pipe/pipe2 | SUPPORTATA+TESTATA | |
| 24 | sched_yield | IMPLEMENTATA NON TESTATA | |
| 32/33/292 | dup/dup2/dup3 | SUPPORTATA+TESTATA | |
| 34 | pause | SUPPORTATA+TESTATA | interrotto da segnale |
| 35/230 | nanosleep/clock_nanosleep | SUPPORTATA+TESTATA | EINTR, relativo + TIMER_ABSTIME (M13) |
| 39/110/186 | getpid/getppid/gettid | SUPPORTATA+TESTATA | getpid = tgid |
| 41 | socket | IMPLEMENTATA+TESTATA | AF_UNIX/AF_INET stream+dgram generici (track D, musl-unix/musl-inet); AF_UNIX wayland-0 = bridge Wayland (musl-wayland); famiglia ignota EAFNOSUPPORT |
| 56 | clone | SUPPORTATA+TESTATA | thread FILES condivisa; posix_spawn VM|VFORK = fork eager |
| 57/58 | fork/vfork | SUPPORTATA+TESTATA | vfork = fork, padre non sospeso (linux-m12); durante exec EAGAIN |
| 59 | execve | SUPPORTATA+TESTATA | rollback/CLOEXEC/de-exec, linux-m12 |
| 60/231 | exit/exit_group | SUPPORTATA+TESTATA | exit = solo thread |
| 61 | wait4 | SUPPORTATA+TESTATA | exit/segnale + WUNTRACED/WCONTINUED, pid 0/<-1 gruppo (M16) |
| 62/200/234 | kill/tkill/tgkill | SUPPORTATA+TESTATA (kill) | process group M16: pid 0/-1/<-1, stop/cont vero (musl-jobctl) |
| 63 | uname | SUPPORTATA+TESTATA | `TushiOS`/`x86_64` |
| 72 | fcntl | SUPPORTATA+TESTATA | vedi fd |
| 79/80/81 | getcwd/chdir/fchdir | SUPPORTATA+TESTATA | cwd condivisa tra thread con identita inode+generation, ENOENT se sostituita/rimossa |
| 83/84/87/258/263 | mkdir/rmdir/unlink(+at) | SUPPORTATA+TESTATA | dirfd reali, mode/umask |
| 102/107 | getuid/geteuid | SUPPORTATA+TESTATA | =uid, niente euid separato (musl-hello check 6) |
| 104/105/106/108 | getgid/setuid/setgid/getegid | IMPLEMENTATA NON TESTATA | getegid =gid; setuid/setgid root-only |
| 158 | arch_prctl | SUPPORTATA+TESTATA | SET_FS/GET_FS (TLS clone) |
| 202 | futex | SUPPORTATA+TESTATA | wait/wake privati + process-shared M16 |
| 217 | getdents64 | SUPPORTATA+TESTATA | /bin elencato |
| 218 | set_tid_address | SUPPORTATA+TESTATA | linux-m12 |
| 228 | clock_gettime | SUPPORTATA+TESTATA | realtime da RTC, monotonic da tick |
| 273/274 | set/get_robust_list | SUPPORTATA+TESTATA | memorizzata, mai percorsa (dichiarato); get di altro task stesso uid reale, uid diverso EPERM, azzerata a execve (musl-review) |
| 97/160/302 | get/setrlimit, prlimit64 | SUPPORTATA+TESTATA | get+set veri, NOFILE EMFILE (M13) |
| 96/229 | gettimeofday/clock_getres | SUPPORTATA+TESTATA | RTC+tick, res 10 ms onesta |
| 36/37/38 | getitimer/alarm/setitimer | SUPPORTATA+TESTATA | solo ITIMER_REAL, per-processo: disarmato a execve e nel figlio fork, delivery a thread che non blocca SIGALRM, tv negativo EINVAL (musl-review) |
| 203/204/309 | affinity/getcpu | SUPPORTATA+TESTATA | solo CPU 0 dichiarato; mask con altre CPU o size<8 EINVAL, getcpu tcache non-NULL EINVAL (musl-review) |
| 324 | membarrier | SUPPORTATA+TESTATA | QUERY=0 onesto, resto EINVAL |
| 334/435 | rseq/clone3 | NON IMPLEMENTATA | ENOSYS onesto, fallback caller |
| 318 | getrandom | SUPPORTATA+TESTATA | DRBG HMAC-SHA256, seed RDSEED/RDRAND o weak-jitter dichiarato (SECURITY.md); musl-hardening exit 56 |
| altro | — | NON IMPLEMENTATA | `-ENOSYS` (provato con 999) |

Path relativi/cwd/dirfd TushiFS con `/proc` e `/dev` virtuali e
symlink veri (M14; hardlink EPERM). Socket Linux AF_UNIX/AF_INET
implementati e testati (track D/M17, vedi tabella completa in
LINUX_SYSCALL_STATUS.md); listen TCP esterno assente (wildcard
0.0.0.0 riesce ma irraggiungibile dall'esterno, limite noto).
