# Linux syscall status (x86-64)

Audit M12 su main M11 `1479350`, aggiornato a chiusura M12 (2026-12-25):
app di prova `linux-m12` (exit 13) + `linux-posix`/`linux-hello`/`linux-dynamic`.
Stati: IMPLEMENTATA+TESTATA = esercitata da app nominata in QEMU;
IMPLEMENTATA NON TESTATA = codice presente, nessuna app nominata;
NON IMPLEMENTATA ENOSYS = ritorna -ENOSYS (o errno onesto dichiarato),
mai successo finto. Ogni numero non in tabella: -ENOSYS.

| N | Syscall | Stato | Semantica/limiti | Errno | Test |
|---|---|---|---|---|---|
| 0 | read | IMPLEMENTATA+TESTATA | console/file/pipe; EINTR su segnale | EBADF EFAULT EINTR EISDIR | linux-posix/hello |
| 1 | write | IMPLEMENTATA+TESTATA | chunked; EPIPE+SIGPIPE | EBADF EFAULT EPIPE | linux-posix |
| 2 | open | IMPLEMENTATA+TESTATA | flag accmode CREAT TRUNC APPEND EXCL DIRECTORY NONBLOCK CLOEXEC NOFOLLOW; mode+umask; O_PATH/TMPFILE ENOSYS | ENOENT EACCES EEXIST ENOTDIR EISDIR | linux-m12/linux-posix |
| 3 | close | IMPLEMENTATA+TESTATA |  | EBADF | linux-posix |
| 4 | stat | IMPLEMENTATA+TESTATA | struct stat x86-64 144B | ENOENT EFAULT | linux-hello |
| 5 | fstat | IMPLEMENTATA+TESTATA | file/FIFO/console | EBADF EFAULT | linux-posix |
| 6 | lstat | IMPLEMENTATA+TESTATA | =stat (niente symlink in TushiFS) | ENOENT | - |
| 7 | poll | IMPLEMENTATA+TESTATA | POLLIN/OUT/HUP/ERR/NVAL | EFAULT EINTR EINVAL | linux-posix |
| 8 | lseek | IMPLEMENTATA+TESTATA | pipe/console ESPIPE | EBADF EINVAL ESPIPE | linux-posix |
| 9 | mmap | IMPLEMENTATA+TESTATA | anon+file MAP_PRIVATE (copia); SHARED/FIXED ENOSYS | EINVAL ENOMEM EBADF | linux-posix/hello |
| 10 | mprotect | IMPLEMENTATA+TESTATA | incl PROT_NONE; W+X EINVAL | EINVAL ENOMEM | linux-posix |
| 11 | munmap | IMPLEMENTATA+TESTATA | solo arena mmap; parziale ok | EINVAL | linux-posix |
| 12 | brk | IMPLEMENTATA+TESTATA | fallimento ritorna break vecchio | - | linux-hello |
| 13 | rt_sigaction | IMPLEMENTATA+TESTATA | handler/mask/restorer; KILL/STOP EINVAL | EINVAL EFAULT | linux-posix |
| 14 | rt_sigprocmask | IMPLEMENTATA+TESTATA | BLOCK/UNBLOCK/SETMASK | EINVAL EFAULT | linux-posix |
| 15 | rt_sigreturn | IMPLEMENTATA+TESTATA | frame ucontext gregset | EFAULT | linux-posix |
| 16 | ioctl | IMPLEMENTATA+TESTATA | TIOCGWINSZ console, FIONREAD; resto ENOTTY | EBADF ENOTTY EFAULT | linux-posix |
| 17 | pread64 | IMPLEMENTATA+TESTATA | offset non si muove; write-only EBADF | EBADF ESPIPE EFAULT | linux-m12/linux-posix |
| 18 | pwrite64 | IMPLEMENTATA+TESTATA | offset NON si muove (fix M11) | EBADF ESPIPE EFAULT | linux-m12 |
| 19 | readv | IMPLEMENTATA NON TESTATA | max 64 iov | EFAULT EBADF | - |
| 20 | writev | IMPLEMENTATA NON TESTATA | max 64 iov | EFAULT EBADF | - |
| 21 | access | IMPLEMENTATA+TESTATA | perm uid/gid reali, cwd | ENOENT EACCES | linux-m12 |
| 22 | pipe | IMPLEMENTATA+TESTATA |  | ENOMEM | linux-posix |
| 24 | sched_yield | IMPLEMENTATA NON TESTATA |  | - | - |
| 25 | mremap | IMPLEMENTATA+TESTATA | arena: shrink in place, grow MAYMOVE+copy | EINVAL ENOMEM EFAULT | linux-m12 |
| 28 | madvise | IMPLEMENTATA+TESTATA | DONTNEED azzera arena anonima; advisory no-op; resto EINVAL | EINVAL ENOMEM | linux-m12 |
| 32 | dup | IMPLEMENTATA+TESTATA |  | EBADF | linux-posix |
| 33 | dup2 | IMPLEMENTATA+TESTATA |  | EBADF EINVAL | linux-posix |
| 34 | pause | IMPLEMENTATA+TESTATA | EINTR | EINTR | linux-posix |
| 35 | nanosleep | IMPLEMENTATA+TESTATA | EINTR + rem | EINVAL EFAULT EINTR | linux-posix |
| 39 | getpid | IMPLEMENTATA+TESTATA | =tgid |  | linux-posix |
| 41 | socket | NON IMPLEMENTATA ENOSYS | ENOSYS provato | ENOSYS | linux-posix |
| 56 | clone | IMPLEMENTATA+TESTATA | thread VM|FS|SIGHAND|THREAD|SETTLS|*SETTID|CLEARTID; senza VM+stack=fork; FILES/altri ENOSYS | EINVAL ENOSYS ENOMEM | linux-posix |
| 57 | fork | IMPLEMENTATA+TESTATA | eager copy, fd offset condiviso, pending non ereditati; fb/shm ENOSYS | ENOMEM ENOSYS | linux-posix |
| 58 | vfork | IMPLEMENTATA+TESTATA | =fork, padre non sospeso (dichiarato) |  | linux-posix? no |
| 59 | execve | IMPLEMENTATA+TESTATA | replace-image, rollback, argv/envp/auxv, PT_INTERP ld-tushi, CLOEXEC, handler reset/IGN, de-exec thread; non-leader/fb/shm ENOSYS | ENOENT ENOEXEC EACCES EFAULT | linux-m12 |
| 60 | exit | IMPLEMENTATA+TESTATA | solo thread |  | linux-posix |
| 61 | wait4 | IMPLEMENTATA+TESTATA | WNOHANG; rusage azzerata; pid<=0 ENOSYS | ECHILD EINVAL EFAULT | linux-posix |
| 62 | kill | IMPLEMENTATA+TESTATA | perm uid; pid<=0 ENOSYS (niente pgrp) | ESRCH EPERM EINVAL | linux-posix |
| 63 | uname | IMPLEMENTATA+TESTATA | TushiOS x86_64 | EFAULT | linux-hello |
| 72 | fcntl | IMPLEMENTATA+TESTATA | DUPFD(_CLOEXEC) GETFD SETFD GETFL SETFL(nonblock); resto ENOSYS | EBADF ENOSYS | linux-posix |
| 74 | fsync | IMPLEMENTATA+TESTATA | flush device; pipe EINVAL, console 0 | EBADF EINVAL | linux-m12 |
| 75 | fdatasync | IMPLEMENTATA+TESTATA | stesso flush (niente metadata separati) | EBADF EINVAL | linux-m12 |
| 76 | truncate | IMPLEMENTATA+TESTATA | permesso write verificato | ENOENT EISDIR EACCES | linux-m12 |
| 77 | ftruncate | IMPLEMENTATA+TESTATA | grow hole zero / shrink libera blocchi | EINVAL EBADF | linux-m12 |
| 79 | getcwd | IMPLEMENTATA+TESTATA | cwd per-processo vera | EINVAL EFAULT | linux-m12 |
| 80 | chdir | IMPLEMENTATA+TESTATA | relativi, permessi x | ENOENT ENOTDIR EACCES | linux-m12 |
| 83 | mkdir | IMPLEMENTATA+TESTATA | mode & ~umask | EEXIST EACCES | linux-m12 |
| 84 | rmdir | IMPLEMENTATA+TESTATA | dir vuota; file ENOTDIR | ENOENT ENOTEMPTY ENOTDIR | linux-m12 |
| 87 | unlink | IMPLEMENTATA+TESTATA | dir EISDIR | ENOENT EACCES EISDIR | linux-m12 |
| 89 | readlink | IMPLEMENTATA+TESTATA | niente symlink: EINVAL se esiste | ENOENT EINVAL | linux-m12 |
| 95 | umask | IMPLEMENTATA+TESTATA | per-processo, ereditata fork/exec |  | linux-m12 |
| 102 | getuid | IMPLEMENTATA NON TESTATA |  | - | - |
| 104 | getgid | IMPLEMENTATA NON TESTATA |  | - | - |
| 105 | setuid | IMPLEMENTATA NON TESTATA | root only, drop irreversibile, caps azzerate | EPERM EINVAL | - |
| 106 | setgid | IMPLEMENTATA NON TESTATA | root only | EPERM EINVAL | - |
| 107 | geteuid | IMPLEMENTATA NON TESTATA | =uid (niente euid separato) |  | - |
| 108 | getegid | IMPLEMENTATA NON TESTATA | =gid |  | - |
| 110 | getppid | IMPLEMENTATA NON TESTATA |  | - | - |
| 115 | getgroups | IMPLEMENTATA+TESTATA | solo gid primario (dichiarato) |  | linux-m12 |
| 127 | rt_sigpending | IMPLEMENTATA+TESTATA |  | EINVAL EFAULT | linux-posix |
| 130 | rt_sigsuspend | IMPLEMENTATA+TESTATA | maschera temporanea, EINTR | EINVAL EFAULT EINTR | linux-m12 |
| 157 | prctl | IMPLEMENTATA+TESTATA | SET/GET_NAME, DUMPABLE, NO_NEW_PRIVS; resto EINVAL | EINVAL EFAULT | linux-m12 |
| 158 | arch_prctl | IMPLEMENTATA+TESTATA | SET/GET_FS, SET/GET_GS | EINVAL EFAULT | linux-m12/linux-posix |
| 186 | gettid | IMPLEMENTATA+TESTATA |  | - | linux-posix |
| 200 | tkill | IMPLEMENTATA NON TESTATA |  | ESRCH EPERM | - |
| 202 | futex | IMPLEMENTATA+TESTATA | WAIT/WAKE(+BITSET) privati (proc,addr), timeout, EINTR | EAGAIN ETIMEDOUT EFAULT | linux-posix |
| 217 | getdents64 | IMPLEMENTATA+TESTATA | max 64 entry/dir dichiarato | EBADF ENOTDIR EINVAL | linux-posix |
| 218 | set_tid_address | IMPLEMENTATA+TESTATA | ritorna tid, clear on exit |  | linux-m12 |
| 228 | clock_gettime | IMPLEMENTATA+TESTATA | REALTIME RTC, MONOTONIC tick | EINVAL EFAULT | linux-posix |
| 230 | clock_nanosleep | IMPLEMENTATA NON TESTATA | solo relativo; ABSTIME ENOSYS | EINVAL ENOSYS | - |
| 231 | exit_group | IMPLEMENTATA+TESTATA | tutti i thread |  | linux-posix |
| 234 | tgkill | IMPLEMENTATA NON TESTATA | verifica tgid | ESRCH EPERM | - |
| 247 | waitid | IMPLEMENTATA+TESTATA | P_ALL/P_PID WEXITED|WNOHANG siginfo; WSTOPPED EINVAL, P_PGID ENOSYS | ECHILD EINVAL EINTR | linux-m12 |
| 257 | openat | IMPLEMENTATA+TESTATA | dirfd reali + AT_FDCWD, mode/umask | EBADF ENOTDIR ENOENT EACCES | linux-m12 |
| 258 | mkdirat | IMPLEMENTATA+TESTATA | dirfd + mode | EEXIST EBADF | linux-m12 |
| 262 | newfstatat | IMPLEMENTATA+TESTATA | dirfd, AT_EMPTY_PATH, NOFOLLOW esatto | EBADF ENOENT | linux-m12 |
| 263 | unlinkat | IMPLEMENTATA+TESTATA | dirfd, AT_REMOVEDIR | EBADF EISDIR ENOTDIR | linux-m12 |
| 265 | linkat | NON IMPLEMENTATA ENOSYS | niente hardlink | ENOSYS | - |
| 266 | symlinkat | NON IMPLEMENTATA ENOSYS | niente symlink | ENOSYS | - |
| 267 | readlinkat | IMPLEMENTATA+TESTATA | EINVAL se esiste (niente symlink) | ENOENT EINVAL EBADF | linux-m12 |
| 269 | faccessat | IMPLEMENTATA+TESTATA | dirfd, mode verificato (fix audit) | EACCES ENOENT | linux-m12 |
| 271 | ppoll | IMPLEMENTATA NON TESTATA | con sigmask | EFAULT EINTR | - |
| 273 | set_robust_list | IMPLEMENTATA NON TESTATA | no-op dichiarato, lista mai percorsa | - | - |
| 292 | dup3 | IMPLEMENTATA+TESTATA | O_CLOEXEC | EINVAL EBADF | linux-posix |
| 293 | pipe2 | IMPLEMENTATA+TESTATA | NONBLOCK/CLOEXEC | EINVAL | linux-posix |
| 302 | prlimit64 | IMPLEMENTATA+TESTATA | get limiti reali (NOFILE 32, STACK 32K); set ENOSYS | ESRCH EINVAL ENOSYS | linux-m12 |
| 316 | renameat2 | IMPLEMENTATA+TESTATA | renameat/renameat2 flags 0; replace file/dir vuota, subtree EINVAL | ENOENT EISDIR ENOTDIR ENOTEMPTY | linux-m12 |
| 318 | getrandom | IMPLEMENTATA+TESTATA | NON crittografico dichiarato | EINVAL EFAULT | linux-hello |
| 332 | statx | IMPLEMENTATA+TESTATA | mask basic senza timestamp (TushiFS non li ha), AT_EMPTY_PATH | ENOENT EINVAL | linux-m12 |
| 81 | fchdir | IMPLEMENTATA+TESTATA | da fd directory | EBADF ENOTDIR EACCES | linux-m12 |
| 82 | rename | IMPLEMENTATA+TESTATA | come renameat | ENOENT EISDIR ENOTDIR | linux-m12 |
| 86/88/265/266 | link/symlink/linkat/symlinkat | NON IMPLEMENTATA ENOSYS | TushiFS non li supporta: EPERM onesto | EPERM | linux-m12 (symlink) |
| 90/91/268 | chmod/fchmod/fchmodat | IMPLEMENTATA+TESTATA | owner o root | EPERM ENOENT EBADF | linux-m12 |
| 92/94/260 | chown/lchown/fchownat | IMPLEMENTATA NON TESTATA | root only, EPERM per utenti | EPERM ENOENT | - |
| 98 | getrusage | IMPLEMENTATA NON TESTATA | cpu time reale, resto zero dichiarato | EFAULT | - |
| 100 | times | IMPLEMENTATA NON TESTATA | tick reali | EFAULT | - |
| 116 | setgroups | IMPLEMENTATA NON TESTATA | gruppi supplementari non modellati: ENOSYS se size>0 | EPERM ENOSYS | - |
| 280/348 | utimensat/futimens | NON IMPLEMENTATA ENOSYS | TushiFS senza timestamp | ENOSYS | - |
| 439 | faccessat2 | IMPLEMENTATA+TESTATA | come faccessat | EACCES ENOENT EINVAL | linux-m12 |
