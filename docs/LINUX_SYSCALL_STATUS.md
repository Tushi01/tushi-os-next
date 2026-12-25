# Linux syscall status (x86-64)

Audit M12 su main M11 `1479350` (2026-12-25), aggiornato a chiusura M12.
Stati: IMPLEMENTATA+TESTATA = esercitata da app nominata in QEMU;
IMPLEMENTATA NON TESTATA = codice presente, nessuna app nominata;
NON IMPLEMENTATA ENOSYS = ritorna -ENOSYS (o errno onesto dichiarato),
mai successo finto. Ogni numero non in tabella: -ENOSYS.

| N | Syscall | Stato | Semantica/limiti | Errno | Test |
|---|---|---|---|---|---|
| 0 | read | IMPLEMENTATA+TESTATA | console/file/pipe; EINTR su segnale | EBADF EFAULT EINTR EISDIR | linux-posix/hello |
| 1 | write | IMPLEMENTATA+TESTATA | chunked; EPIPE+SIGPIPE | EBADF EFAULT EPIPE | linux-posix |
| 2 | open | IMPLEMENTATA+TESTATA | flag: accmode CREAT TRUNC APPEND EXCL DIRECTORY NONBLOCK CLOEXEC; O_PATH/TMPFILE ENOSYS | ENOENT EACCES EEXIST ENOTDIR EISDIR | linux-posix |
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
| 17 | pread64 | IMPLEMENTATA NON TESTATA | offset non muove fd; write-only EBADF | EBADF ESPIPE EFAULT | linux-posix (neg) |
| 18 | pwrite64 | IMPLEMENTATA NON TESTATA | seek+write: offset si muove (dichiarato) | EBADF ESPIPE | - |
| 19 | readv | IMPLEMENTATA NON TESTATA | max 64 iov | EFAULT EBADF | - |
| 20 | writev | IMPLEMENTATA NON TESTATA | max 64 iov | EFAULT EBADF | - |
| 21 | access | IMPLEMENTATA NON TESTATA | perm uid/gid reali | ENOENT EACCES | - |
| 22 | pipe | IMPLEMENTATA+TESTATA |  | ENOMEM | linux-posix |
| 24 | sched_yield | IMPLEMENTATA NON TESTATA |  | - | - |
| 25 | mremap | NON IMPLEMENTATA ENOSYS | -> M12 se giustificato | ENOSYS | - |
| 28 | madvise | NON IMPLEMENTATA ENOSYS | -> M12 DONTNEED/advisory | ENOSYS | - |
| 32 | dup | IMPLEMENTATA+TESTATA |  | EBADF | linux-posix |
| 33 | dup2 | IMPLEMENTATA+TESTATA |  | EBADF EINVAL | linux-posix |
| 34 | pause | IMPLEMENTATA+TESTATA | EINTR | EINTR | linux-posix |
| 35 | nanosleep | IMPLEMENTATA+TESTATA | EINTR + rem | EINVAL EFAULT EINTR | linux-posix |
| 39 | getpid | IMPLEMENTATA+TESTATA | =tgid |  | linux-posix |
| 41 | socket | NON IMPLEMENTATA ENOSYS | ENOSYS provato | ENOSYS | linux-posix |
| 56 | clone | IMPLEMENTATA+TESTATA | thread VM|FS|SIGHAND|THREAD|SETTLS|*SETTID|CLEARTID; senza VM+stack=fork; FILES/altri ENOSYS | EINVAL ENOSYS ENOMEM | linux-posix |
| 57 | fork | IMPLEMENTATA+TESTATA | eager copy, fd offset condiviso, pending non ereditati; fb/shm ENOSYS | ENOMEM ENOSYS | linux-posix |
| 58 | vfork | IMPLEMENTATA+TESTATA | =fork, padre non sospeso (dichiarato) |  | linux-posix? no |
| 59 | execve | NON IMPLEMENTATA ENOSYS | ENOSYS provato -> target M12 | ENOSYS | linux-posix |
| 60 | exit | IMPLEMENTATA+TESTATA | solo thread |  | linux-posix |
| 61 | wait4 | IMPLEMENTATA+TESTATA | WNOHANG; rusage azzerata; pid<=0 ENOSYS | ECHILD EINVAL EFAULT | linux-posix |
| 62 | kill | IMPLEMENTATA+TESTATA | perm uid; pid<=0 ENOSYS (niente pgrp) | ESRCH EPERM EINVAL | linux-posix |
| 63 | uname | IMPLEMENTATA+TESTATA | TushiOS x86_64 | EFAULT | linux-hello |
| 72 | fcntl | IMPLEMENTATA+TESTATA | DUPFD(_CLOEXEC) GETFD SETFD GETFL SETFL(nonblock); resto ENOSYS | EBADF ENOSYS | linux-posix |
| 74 | fsync | NON IMPLEMENTATA ENOSYS | -> M12 | ENOSYS | - |
| 75 | fdatasync | NON IMPLEMENTATA ENOSYS | -> M12 | ENOSYS | - |
| 76 | truncate | NON IMPLEMENTATA ENOSYS | -> M12 | ENOSYS | - |
| 77 | ftruncate | NON IMPLEMENTATA ENOSYS | -> M12 | ENOSYS | - |
| 79 | getcwd | IMPLEMENTATA NON TESTATA | sempre / (cwd non esiste) -> M12 | EINVAL EFAULT | - |
| 80 | chdir | IMPLEMENTATA NON TESTATA | solo /; altre ENOSYS -> M12 | ENOENT ENOSYS | - |
| 83 | mkdir | IMPLEMENTATA NON TESTATA | mode ignorata (0755) -> M12 umask | EEXIST EACCES | - |
| 84 | rmdir | IMPLEMENTATA NON TESTATA | =unlink (ENOTEMPTY se piena) | ENOENT ENOTEMPTY | - |
| 87 | unlink | IMPLEMENTATA NON TESTATA |  | ENOENT EACCES | - |
| 89 | readlink | NON IMPLEMENTATA ENOSYS | -> M12 EINVAL (niente symlink) | ENOSYS | - |
| 95 | umask | NON IMPLEMENTATA ENOSYS | -> M12 | ENOSYS | - |
| 102 | getuid | IMPLEMENTATA NON TESTATA |  | - | - |
| 104 | getgid | IMPLEMENTATA NON TESTATA |  | - | - |
| 105 | setuid | IMPLEMENTATA NON TESTATA | root only, drop irreversibile, caps azzerate | EPERM EINVAL | - |
| 106 | setgid | IMPLEMENTATA NON TESTATA | root only | EPERM EINVAL | - |
| 107 | geteuid | IMPLEMENTATA NON TESTATA | =uid (niente euid separato) |  | - |
| 108 | getegid | IMPLEMENTATA NON TESTATA | =gid |  | - |
| 110 | getppid | IMPLEMENTATA NON TESTATA |  | - | - |
| 115 | getgroups | NON IMPLEMENTATA ENOSYS | -> M12 | ENOSYS | - |
| 127 | rt_sigpending | IMPLEMENTATA+TESTATA |  | EINVAL EFAULT | linux-posix |
| 130 | rt_sigsuspend | IMPLEMENTATA NON TESTATA |  | EINVAL EFAULT EINTR | - |
| 157 | prctl | NON IMPLEMENTATA ENOSYS | -> M12 minimo | ENOSYS | - |
| 158 | arch_prctl | IMPLEMENTATA+TESTATA | SET_FS/GET_FS; GS -> M12 | EINVAL EFAULT | linux-posix |
| 186 | gettid | IMPLEMENTATA+TESTATA |  | - | linux-posix |
| 200 | tkill | IMPLEMENTATA NON TESTATA |  | ESRCH EPERM | - |
| 202 | futex | IMPLEMENTATA+TESTATA | WAIT/WAKE(+BITSET) privati (proc,addr), timeout, EINTR | EAGAIN ETIMEDOUT EFAULT | linux-posix |
| 217 | getdents64 | IMPLEMENTATA+TESTATA | max 64 entry/dir dichiarato | EBADF ENOTDIR EINVAL | linux-posix |
| 218 | set_tid_address | IMPLEMENTATA NON TESTATA | ritorna tid, clear on exit | - | - |
| 228 | clock_gettime | IMPLEMENTATA+TESTATA | REALTIME RTC, MONOTONIC tick | EINVAL EFAULT | linux-posix |
| 230 | clock_nanosleep | IMPLEMENTATA NON TESTATA | solo relativo; ABSTIME ENOSYS | EINVAL ENOSYS | - |
| 231 | exit_group | IMPLEMENTATA+TESTATA | tutti i thread |  | linux-posix |
| 234 | tgkill | IMPLEMENTATA NON TESTATA | verifica tgid | ESRCH EPERM | - |
| 247 | waitid | NON IMPLEMENTATA ENOSYS | -> M12 | ENOSYS | - |
| 257 | openat | IMPLEMENTATA+TESTATA | solo AT_FDCWD -> M12 dirfd reali | ENOSYS(dirfd) ENOENT | linux-posix |
| 258 | mkdirat | IMPLEMENTATA NON TESTATA | solo AT_FDCWD | ENOSYS(dirfd) | - |
| 262 | newfstatat | IMPLEMENTATA NON TESTATA | solo AT_FDCWD; flag ignorati | ENOSYS(dirfd) | - |
| 263 | unlinkat | IMPLEMENTATA NON TESTATA | solo AT_FDCWD; AT_REMOVEDIR ignorato | ENOSYS(dirfd) | - |
| 265 | linkat | NON IMPLEMENTATA ENOSYS | niente hardlink | ENOSYS | - |
| 266 | symlinkat | NON IMPLEMENTATA ENOSYS | niente symlink | ENOSYS | - |
| 267 | readlinkat | NON IMPLEMENTATA ENOSYS | -> M12 | ENOSYS | - |
| 269 | faccessat | IMPLEMENTATA NON TESTATA | solo AT_FDCWD; mode NON verificata (bug audit) | ENOSYS(dirfd) | - |
| 271 | ppoll | IMPLEMENTATA NON TESTATA | con sigmask | EFAULT EINTR | - |
| 273 | set_robust_list | IMPLEMENTATA NON TESTATA | no-op dichiarato, lista mai percorsa | - | - |
| 292 | dup3 | IMPLEMENTATA+TESTATA | O_CLOEXEC | EINVAL EBADF | linux-posix |
| 293 | pipe2 | IMPLEMENTATA+TESTATA | NONBLOCK/CLOEXEC | EINVAL | linux-posix |
| 302 | prlimit64 | NON IMPLEMENTATA ENOSYS | ENOSYS onesto | ENOSYS | - |
| 316 | renameat2 | NON IMPLEMENTATA ENOSYS | -> M12 (renameat 264 idem) | ENOSYS | - |
| 318 | getrandom | IMPLEMENTATA+TESTATA | NON crittografico dichiarato | EINVAL EFAULT | linux-hello |
| 332 | statx | NON IMPLEMENTATA ENOSYS | -> M12 | ENOSYS | - |
