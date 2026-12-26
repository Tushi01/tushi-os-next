# Linux syscall status (x86-64)

Audit M12 su main M11 `1479350`, aggiornato M13-M20 +
SWARM3 track B git integrato (rebase union) su f905c62 track F curl HTTPS su 350b7e3 hardening su main 6859b6f (=1a91b65 SWARM3 track A timestamp +3 fix CI PR19) su 442e894 WAYLAND2 su main 24cfd08 (CPython/glibc2/tools/M17, M16+audit G+M17+tools+glibc2+CPython+wayland2+timestamps+hardening+curl-https+git+cairo+installer sistema completo, 2026-12-26, host 1103/boot 197): app di prova `linux-m12` (exit 13),
`musl-userspace` (exit 46, FHS/dev/proc/symlink) +
`linux-posix`/`linux-hello`/`linux-dynamic` + app musl nominate
(statiche exit 31-37, dinamiche 41-45, vedi
LINUX_APPLICATION_MATRIX.md). Ogni
syscall con fd da utente valida l'fd 64-bit completo prima di
indicizzare la tabella: fd ostile `2^32+fd_valido` = EBADF su
tutte (provato), mai troncamento.
Stati: IMPLEMENTATA+TESTATA = esercitata da app nominata in QEMU;
IMPLEMENTATA NON TESTATA = codice presente, nessuna app nominata;
NON IMPLEMENTATA ENOSYS = ritorna -ENOSYS (o errno onesto dichiarato),
mai successo finto. Ogni numero non in tabella: -ENOSYS.

| N | Syscall | Stato | Semantica/limiti | Errno | Test |
|---|---|---|---|---|---|
| 0 | read | IMPLEMENTATA+TESTATA | console/file/pipe; EINTR su segnale | EBADF EFAULT EINTR EISDIR | linux-posix/hello |
| 1 | write | IMPLEMENTATA+TESTATA | chunked; EPIPE+SIGPIPE | EBADF EFAULT EPIPE | linux-posix |
| 2 | open | IMPLEMENTATA+TESTATA | flag accmode CREAT TRUNC APPEND EXCL(lstat: dangling EEXIST) DIRECTORY NONBLOCK CLOEXEC NOFOLLOW(ELOOP su link, M14); symlink seguiti, dangling+CREAT crea target; /dev /proc virtuali; mode+umask; O_PATH/O_SEARCH implementato track D (FD_FLAG_PATH, I/O EBADF, read-perm semplificazione dichiarata); O_TMPFILE ENOSYS | ENOENT EACCES EEXIST ENOTDIR EISDIR ELOOP EROFS | musl-userspace/linux-m12 |
| 3 | close | IMPLEMENTATA+TESTATA |  | EBADF | linux-posix |
| 4 | stat | IMPLEMENTATA+TESTATA | struct stat x86-64 144B, atime/mtime/ctime veri (epoch su immagini pre-timestamp) | ENOENT EFAULT | linux-hello/musl-timestamps |
| 5 | fstat | IMPLEMENTATA+TESTATA | file/FIFO/console | EBADF EFAULT | linux-posix |
| 6 | lstat | IMPLEMENTATA+TESTATA | link finale non seguito (M14), S_IFLNK+size target | ENOENT | musl-userspace/linux-m12 |
| 7 | poll | IMPLEMENTATA+TESTATA | POLLIN/OUT/HUP/ERR/NVAL | EFAULT EINTR EINVAL | linux-posix |
| 8 | lseek | IMPLEMENTATA+TESTATA | pipe/console ESPIPE | EBADF EINVAL ESPIPE | linux-posix |
| 9 | mmap | IMPLEMENTATA+TESTATA | anon+file MAP_PRIVATE (copia); MAP_FIXED/NOREPLACE in arena+finestra brk (M13, segmenti ld-musl); DENYWRITE/EXECUTABLE/LOCKED accettati (track C); MAP_SHARED su memfd (Wayland) e su file regolare vero (M16: page cache kernel per (path,inode), frame condivisi tra processi, writeback msync/munmap/exec/exit cappato a size corrente, max 4MiB/8 mapping, PROT_WRITE richiede fd scrivibile EACCES, solo file regolari ENODEV); MAP_FIXED/NOREPLACE privato implementato (arena+finestra brk, fuori EINVAL); MAP_SHARED anon ENOSYS e MAP_SHARED|FIXED ENOSYS dichiarati; cap 8 = solo mapping MAP_SHARED file/processo (non mmap privati/memfd); hint senza FIXED ignorato; oltre EOF MAP_SHARED zeri, niente SIGBUS; flag ignoti EINVAL | EINVAL ENOMEM EBADF EEXIST ENOSYS EACCES ENODEV | musl-dyn-*/musl-jobctl |
| 10 | mprotect | IMPLEMENTATA+TESTATA | incl PROT_NONE; W+X EINVAL | EINVAL ENOMEM | linux-posix |
| 11 | munmap | IMPLEMENTATA+TESTATA | arena mmap + finestra brk; parziale ok; MAP_SHARED solo whole-mapping con writeback (parziale EINVAL dichiarato M16) | EINVAL | musl-*/musl-jobctl |
| 12 | brk | IMPLEMENTATA+TESTATA | fallimento ritorna break vecchio | - | linux-hello |
| 13 | rt_sigaction | IMPLEMENTATA+TESTATA | handler/mask/restorer; KILL/STOP EINVAL | EINVAL EFAULT | linux-posix |
| 14 | rt_sigprocmask | IMPLEMENTATA+TESTATA | BLOCK/UNBLOCK/SETMASK | EINVAL EFAULT | linux-posix |
| 15 | rt_sigreturn | IMPLEMENTATA+TESTATA | frame ucontext gregset | EFAULT | linux-posix |
| 16 | ioctl | IMPLEMENTATA+TESTATA | TIOCGWINSZ/FIONREAD console+/dev/tty; TIOCGPGRP/TIOCSPGRP job control M16 (fg group console, SIGTTOU da background se non bloccato/ignorato, gruppo altra sessione EPERM, inesistente ESRCH); TCGETS ENOTTY (niente termios/TOSTOP, isatty vero) | EBADF ENOTTY EFAULT EPERM ESRCH EINTR | musl-userspace/musl-jobctl |
| 17 | pread64 | IMPLEMENTATA+TESTATA | offset non si muove; write-only EBADF; fd invalido EBADF, pipe/console ESPIPE; buffer su stack kernel | EBADF ESPIPE EFAULT | linux-m12/linux-posix |
| 18 | pwrite64 | IMPLEMENTATA+TESTATA | offset NON si muove (fix M11); buffer su stack kernel | EBADF ESPIPE EFAULT | linux-m12 |
| 19 | readv | IMPLEMENTATA+TESTATA | max 64 iov | EFAULT EBADF | musl stdio |
| 20 | writev | IMPLEMENTATA+TESTATA | max 64 iov | EFAULT EBADF | musl stdio |
| 21 | access | IMPLEMENTATA+TESTATA | perm uid/gid reali, cwd, segue symlink, W_OK su root ro EROFS | ENOENT EACCES EROFS | musl-userspace/linux-m12 |
| 22 | pipe | IMPLEMENTATA+TESTATA |  | ENOMEM | linux-posix |
| 24 | sched_yield | IMPLEMENTATA NON TESTATA |  | - | - |
| 26 | msync | IMPLEMENTATA+TESTATA | writeback vero pagine MAP_SHARED nel range (M16); MS_ASYNC/MS_SYNC/MS_INVALIDATE validati, ASYNC+SYNC EINVAL; range non mappato ENOMEM | EINVAL ENOMEM | musl-jobctl |
| 25 | mremap | IMPLEMENTATA+TESTATA | arena: shrink in place, grow MAYMOVE+copy, bounce su stack kernel | EINVAL ENOMEM EFAULT | linux-m12 |
| 27 | mincore | IMPLEMENTATA+TESTATA | bit0 present vero (walk PTE); PROT_NONE=0; pagina non mappata ENOMEM; addr non allineato EINVAL | EINVAL ENOMEM EFAULT | glibc-fileio/grep-sys |
| 28 | madvise | IMPLEMENTATA+TESTATA | DONTNEED/FREE azzerano arena anonima (M13); advisory noti 0-4,10-25 no-op su range validato; REMOVE ENOSYS; ignoti EINVAL | EINVAL ENOMEM ENOSYS | musl-syscall/linux-m12 |
| 32 | dup | IMPLEMENTATA+TESTATA |  | EBADF | linux-posix |
| 33 | dup2 | IMPLEMENTATA+TESTATA |  | EBADF EINVAL | linux-posix |
| 34 | pause | IMPLEMENTATA+TESTATA | EINTR | EINTR | linux-posix |
| 35 | nanosleep | IMPLEMENTATA+TESTATA | EINTR + rem | EINVAL EFAULT EINTR | musl-time-signal/linux-posix |
| 39 | getpid | IMPLEMENTATA+TESTATA | =tgid |  | linux-posix |
| 40 | sendfile | IMPLEMENTATA+TESTATA | copia vera file regolare -> file/pipe/console/socket via staging kernel; offset esplicito pread+aggiornato in place (fd in intatto), NULL usa/avanza offset in; out file avanza offset; cap 1 MiB/chiamata dichiarato (short count); in non regolare/out O_APPEND/stesso inode EINVAL | EINVAL EBADF EFAULT EFBIG EPIPE | glibc-syscall |
| 23 | select | IMPLEMENTATA+TESTATA | fd_set 128B, nfds<=1024, bit>=32/chiusi EBADF, timeout timeval | EBADF EINVAL EFAULT EINTR | musl-epoll |
| 41 | socket | IMPLEMENTATA+TESTATA | AF_UNIX/AF_INET, STREAM/DGRAM, NONBLOCK/CLOEXEC in type, proto 0/TCP/UDP | EAFNOSUPPORT EPROTOTYPE EPROTONOSUPPORT EMFILE | musl-unix/musl-inet/linux-posix |
| 42 | connect | IMPLEMENTATA+TESTATA | unix path/abstract (symlink seguiti, identity inode+generation del file socket + write perm verificati: file sostituito = ECONNREFUSED, audit G; incl. `/run/user/1000/wayland-0` listener kernel-owned bridge Wayland), inet loopback + TCP esterno persistente M17 (blocking con timeout SNDTIMEO/15s, nonblock EINPROGRESS/EALREADY, completamento via poll+SO_ERROR, ECONNREFUSED da RST/ICMP), UDP esterno con endpoint persistente | ENOENT ECONNREFUSED EACCES EPROTOTYPE EISCONN EINPROGRESS EALREADY ETIMEDOUT ENETUNREACH | musl-unix/musl-inet/musl-net |
| 43/288 | accept/accept4 | IMPLEMENTATA+TESTATA | NONBLOCK/CLOEXEC (accept4), addr peer, EAGAIN nonblock | EINVAL EAGAIN EINTR EMFILE | musl-unix/musl-inet |
| 44/45 | sendto/recvfrom | IMPLEMENTATA+TESTATA | stream+dgram locali+esterni M17 (sendto unix con addr esplicito: stessa identity+write-perm di connect, audit G), MSG_DONTWAIT/PEEK/WAITALL/NOSIGNAL/TRUNC; altri MSG EINVAL; dgram locale/unix max 1024B, esterno max 1472B (MTU, niente frammentazione) EMSGSIZE dichiarato; UDP connected: ICMP port-unreachable -> ECONNREFUSED; broadcast solo con SO_BROADCAST | EPIPE EMSGSIZE EAGAIN ECONNREFUSED ECONNRESET EDESTADDRREQ EACCES | musl-unix/musl-inet/musl-net |
| 46/47 | sendmsg/recvmsg | IMPLEMENTATA+TESTATA | iov<=64; ancillary generico EINVAL dichiarato (controllen azzerato in recv), eccetto SCM_RIGHTS di un memfd su connessione Wayland -> shm id nativo al desktop (dichiarato, docs/WAYLAND.md) | EINVAL EFAULT | musl-inet/musl-wayland |
| 48 | shutdown | IMPLEMENTATA+TESTATA | RD scarta rx/EOF, WR EOF al peer + EPIPE in send | ENOTCONN EINVAL | musl-unix/musl-inet |
| 49 | bind | IMPLEMENTATA+TESTATA | unix: path canonicalizzato (parent symlink), lstat: esistente o symlink dangling = EADDRINUSE (target mai creato, audit G), file VFS creato 0777&~umask con identity inode+generation registrata (stat regolare, niente inode socket in TushiFS dichiarato), abstract senza file; inet loopback/0.0.0.0/IP proprio, porta effimera, <1024 EACCES non-root | EADDRINUSE EADDRNOTAVAIL EACCES | musl-unix/musl-inet |
| 50 | listen | IMPLEMENTATA+TESTATA | backlog 1..16 locale (loopback/wildcard), connect oltre backlog blocca/EAGAIN nonblock; listen su IP esterno EOPNOTSUPP dichiarato (TCP esterno solo client M17); LIMITE NOTO: listen su wildcard 0.0.0.0 riesce ma e' irraggiungibile dall'esterno in silenzio (nessun endpoint wire per listener TCP: raggiungibile solo da connect locali, a differenza dell'IP esterno che rifiuta onesto) — fix proposto: EOPNOTSUPP anche per wildcard finche' listen esterno non esiste, oppure endpoint wire vero | EINVAL EOPNOTSUPP | musl-unix/musl-inet |
| 51/52 | getsockname/getpeername | IMPLEMENTATA+TESTATA | unix path/abstract, inet ip:porta; truncamento con len vera | ENOTCONN EFAULT | musl-unix/musl-inet |
| 53 | socketpair | IMPLEMENTATA+TESTATA | AF_UNIX stream/dgram | EAFNOSUPPORT EPROTOTYPE | musl-epoll |
| 54/55 | setsockopt/getsockopt | IMPLEMENTATA+TESTATA | SOL_SOCKET REUSEADDR/KEEPALIVE/BROADCAST/PRIORITY/RCVLOWAT/SNDLOWAT/LINGER(0=RST in close)/TYPE/DOMAIN/PROTOCOL/ERROR/RCVBUF/SNDBUF (memorizzati, ring fissi dichiarati)/RCVTIMEO/SNDTIMEO veri; IPPROTO_IP TTL/TOS applicati sul filo; IPPROTO_TCP NODELAY/MAXSEG/KEEPIDLE/KEEPINTVL/KEEPCNT (timing keepalive memorizzati, niente probe dichiarati); resto ENOPROTOOPT | ENOPROTOOPT EINVAL | musl-inet/musl-net |
| 213/291 | epoll_create/epoll_create1 | IMPLEMENTATA+TESTATA | CLOEXEC; size<=0 EINVAL | EINVAL EMFILE | musl-epoll |
| 232/281/441 | epoll_wait/epoll_pwait/epoll_pwait2 | IMPLEMENTATA+TESTATA | maxevents<=128 dichiarato, timeout ms/timespec, sigmask pwait/pwait2, EINTR; target chiuso esce dal set (snapshot fd+encoded+generation; dup poi close originale NON mantiene entry, dichiarato) | EINVAL EFAULT EINTR | musl-epoll |
| 233 | epoll_ctl | IMPLEMENTATA+TESTATA | ADD/MOD/DEL, ET/ONESHOT/RDHUP veri, max 32 entry/epoll; epoll-in-epoll EINVAL dichiarato | EEXIST ENOENT EINVAL EBADF | musl-epoll |
| 270 | pselect6 | IMPLEMENTATA+TESTATA | timespec + sigmask (struct ss/ss_len) | EBADF EINVAL EFAULT EINTR | musl-epoll |
| 282/289 | signalfd/signalfd4 | IMPLEMENTATA+TESTATA | mask sostituibile su fd esistente, siginfo 128B (ssi_pid/uid=0 dichiarato: pending senza sender), consuma pending del thread-group proprietario | EINVAL EAGAIN EINTR | musl-epoll |
| 283/286/287 | timerfd_create/settime/gettime | IMPLEMENTATA+TESTATA | MONOTONIC/REALTIME/BOOTTIME, ABSTIME, intervallo, expirations u64, grana 10ms PIT dichiarata | EINVAL EAGAIN EINTR | musl-epoll |
| 284/290 | eventfd/eventfd2 | IMPLEMENTATA+TESTATA | contatore u64, SEMAPHORE, NONBLOCK/CLOEXEC, overflow EAGAIN/blocco, len<8 EINVAL | EINVAL EAGAIN EINTR | musl-epoll |
| 319 | memfd_create | IMPLEMENTATA+TESTATA | nome validato (EFAULT/EINVAL audit G), ftruncate alloca shm nativo (max 8MiB, no resize EINVAL), mmap MAP_SHARED stessa memoria del desktop (prot non enforced RW+NX, offset 0 dichiarato); sealing ENOSYS; fork con memfd aperto ENOSYS dichiarato | EINVAL ENOMEM EFAULT | musl-wayland |
| 56 | clone | IMPLEMENTATA+TESTATA | thread VM|FS|FILES(condivisa M13)|SIGHAND|THREAD|SYSVSEM|SETTLS|*SETTID|CLEARTID|DETACHED; fork con stack e shape posix_spawn VM|VFORK=fork eager dichiarato; VM senza VFORK/THREAD ENOSYS; durante exec EAGAIN (gate) | EINVAL ENOSYS ENOMEM EAGAIN | musl-pthread/musl-proc/linux-m12 |
| 57 | fork | IMPLEMENTATA+TESTATA | eager copy, fd offset condiviso, pending non ereditati, pgid/sid ereditati, MAP_SHARED file ereditato stessi frame/VA (M16); fb/shm nativo ENOSYS; durante exec EAGAIN (gate) | ENOMEM ENOSYS EAGAIN | linux-posix/musl-jobctl |
| 58 | vfork | IMPLEMENTATA+TESTATA | =fork, padre non sospeso (dichiarato) | ENOMEM EAGAIN | linux-m12 |
| 59 | execve | IMPLEMENTATA+TESTATA | replace-image, rollback totale pre-load, argv/envp/auxv completa, PT_INTERP generalizzato VFS (ld-tushi/ld-musl/qualsiasi, negativi ENOENT/ENOEXEC/EACCES provati M13), static-PIE ET_DYN, CLOEXEC, handler reset/IGN, caps azzerate al commit, de-exec con re-scan SIGKILL senza timeout, gate clone/fork EAGAIN; non-leader/fb/shm ENOSYS | ENOENT ENOEXEC EACCES EFAULT EAGAIN | musl-proc/linux-m12 |
| 60 | exit | IMPLEMENTATA+TESTATA | solo thread |  | linux-posix |
| 61 | wait4 | IMPLEMENTATA+TESTATA | WNOHANG/WUNTRACED/WCONTINUED (M16, status stop (sig<<8)\|0x7f, cont 0xffff, riportati una volta); pid 0=gruppo caller, <-1=gruppo; rusage azzerata; pid ostile ECHILD; EFAULT non perde lo status (peek/commit) | ECHILD EINVAL EFAULT EINTR | linux-m12/musl-jobctl |
| 62 | kill | IMPLEMENTATA+TESTATA | perm uid; pid 0=gruppo proprio, -1=broadcast permessi eccetto init/self, <-1=gruppo (M16), ESRCH nessun target, EPERM nessuno permesso; SIGSTOP/TSTP/TTIN/TTOU fermano davvero il thread-group, SIGCONT riprende anche bloccato/ignorato, SIGKILL uccide fermato | ESRCH EPERM EINVAL ENOSYS | linux-posix/musl-jobctl |
| 63 | uname | IMPLEMENTATA+TESTATA | TushiOS x86_64 | EFAULT | linux-hello |
| 72 | fcntl | IMPLEMENTATA+TESTATA | DUPFD(_CLOEXEC) GETFD SETFD GETFL SETFL(nonblock); GETLK/SETLK/SETLKW lock POSIX byte-range veri (owner tgid, chiave inode, conflitto EAGAIN, SETLKW poll+EINTR; semplificazioni dichiarate in syscall.c: reap lazy a owner morto, niente split range, niente deadlock detection); resto ENOSYS | EBADF EINVAL EAGAIN ENOLCK EINTR ENOSYS | linux-posix, sqlite-test (BUSY da contender forkato) |
| 74 | fsync | IMPLEMENTATA+TESTATA | flush device; pipe/char-dev EINVAL, console/proc 0 | EBADF EINVAL | musl-userspace/linux-m12 |
| 75 | fdatasync | IMPLEMENTATA+TESTATA | stesso flush (niente metadata separati) | EBADF EINVAL | linux-m12 |
| 76 | truncate | IMPLEMENTATA+TESTATA | segue symlink, permesso write; /dev no-op, /proc EACCES/EINVAL | ENOENT EISDIR EACCES | musl-userspace/linux-m12 |
| 77 | ftruncate | IMPLEMENTATA+TESTATA | grow hole zero / shrink libera blocchi; fd invalido EBADF, dir/read-only EINVAL | EINVAL EBADF | linux-m12 |
| 79 | getcwd | IMPLEMENTATA+TESTATA | cwd condivisa tra thread con identita inode+generation; cwd sostituita/rimossa/overflow rename = ENOENT | ENOENT EINVAL EFAULT | linux-m12 |
| 80 | chdir | IMPLEMENTATA+TESTATA | relativi, permessi x, cattura identita cwd, muove tutti i thread | ENOENT ENOTDIR EACCES | linux-m12 |
| 83 | mkdir | IMPLEMENTATA+TESTATA | mode 12 bit & ~umask (sticky ok); /proc /dev EROFS | EEXIST EACCES EROFS | musl-userspace/linux-m12 |
| 84 | rmdir | IMPLEMENTATA+TESTATA | dir vuota; file/symlink ENOTDIR; sticky EPERM | ENOENT ENOTEMPTY ENOTDIR EPERM | musl-userspace/linux-m12 |
| 87 | unlink | IMPLEMENTATA+TESTATA | dir EISDIR; symlink unlinkato se stesso; sticky EPERM; virtuale EROFS | ENOENT EACCES EISDIR EPERM EROFS | musl-userspace/linux-m12 |
| 89 | readlink | IMPLEMENTATA+TESTATA | target vero (anche /proc/self->pid); non-link EINVAL | ENOENT EINVAL | musl-userspace/linux-m12 |
| 95 | umask | IMPLEMENTATA+TESTATA | condivisa tra thread, ereditata fork/exec |  | linux-m12 |
| 102 | getuid | IMPLEMENTATA+TESTATA | uid reale del task |  | musl-hello (check 6, =1000) |
| 104 | getgid | IMPLEMENTATA NON TESTATA |  | - | - |
| 105 | setuid | IMPLEMENTATA NON TESTATA | root only, drop irreversibile, caps azzerate | EPERM EINVAL | - |
| 106 | setgid | IMPLEMENTATA NON TESTATA | root only | EPERM EINVAL | - |
| 107 | geteuid | IMPLEMENTATA+TESTATA | =uid (niente euid separato; fallthrough 102/107 nel dispatch) |  | musl-hello (check 6, =1000) |
| 108 | getegid | IMPLEMENTATA NON TESTATA | =gid |  | - |
| 109 | setpgid | IMPLEMENTATA+TESTATA | self/figlio, stessa sessione, session leader EPERM, figlio exec EACCES, gruppo target esistente stessa sessione o nuovo (M16) | ESRCH EPERM EACCES EINVAL | musl-jobctl |
| 110 | getppid | IMPLEMENTATA NON TESTATA |  | - | - |
| 111 | getpgrp | IMPLEMENTATA+TESTATA | pgid vero (M16) | - | musl-jobctl |
| 112 | setsid | IMPLEMENTATA+TESTATA | nuova sessione+gruppo, leader EPERM (M16) | EPERM | musl-jobctl |
| 121 | getpgid | IMPLEMENTATA+TESTATA | 0=self, altro pid, ESRCH inesistente (M16) | ESRCH | musl-jobctl |
| 124 | getsid | IMPLEMENTATA+TESTATA | 0=self, altro pid, ESRCH inesistente (M16) | ESRCH | musl-jobctl |
| 115 | getgroups | IMPLEMENTATA+TESTATA | solo gid primario (dichiarato); size<0 EINVAL senza scrivere | EINVAL EFAULT | linux-m12 |
| 127 | rt_sigpending | IMPLEMENTATA+TESTATA |  | EINVAL EFAULT | linux-posix |
| 130 | rt_sigsuspend | IMPLEMENTATA+TESTATA | maschera temporanea, EINTR | EINVAL EFAULT EINTR | linux-m12 |
| 131 | sigaltstack | IMPLEMENTATA+TESTATA | stack alternativo per-thread vero: delivery SA_ONSTACK sul frame in cima all'altstack, uc_stack nel frame, restore in rt_sigreturn; fork eredita, execve disabilita, clone no; size<MINSIGSTKSZ ENOMEM, flag ignoti/SS_ONSTACK in set EINVAL, cambio mentre on-stack EPERM | EINVAL ENOMEM EPERM EFAULT | glibc-syscall/grep-sys |
| 137/138 | statfs/fstatfs | IMPLEMENTATA+TESTATA | geometria TushiFS reale mount root: magic TUSH, bsize/frsize 4096, blocchi dati, blocchi+inode liberi contati veri (bitmap+scan tabella inode), namelen 48, flags ST_NOSUID\|ST_NODEV; path inesistente ENOENT; fstatfs su pipe/console/socket EINVAL dichiarato (niente pipefs) | ENOENT EBADF EINVAL EFAULT | glibc-syscall/sed-sys |
| 157 | prctl | IMPLEMENTATA+TESTATA | SET/GET_NAME (padding zero), DUMPABLE, NO_NEW_PRIVS vero/irreversibile/sopravvive a exec; resto EINVAL | EINVAL EFAULT | linux-m12 |
| 158 | arch_prctl | IMPLEMENTATA+TESTATA | SET/GET_FS, SET/GET_GS | EINVAL EFAULT | linux-m12/linux-posix |
| 186 | gettid | IMPLEMENTATA+TESTATA |  | - | linux-posix |
| 200 | tkill | IMPLEMENTATA NON TESTATA |  | ESRCH EPERM | - |
| 201 | time | IMPLEMENTATA+TESTATA | secondi realtime RTC, store via puntatore | EFAULT | mawk-sys |
| 202 | futex | IMPLEMENTATA+TESTATA | WAIT/WAKE(+BITSET) privati (proc,addr) e process-shared senza FUTEX_PRIVATE_FLAG chiave frame fisico (M16, mutex pshared provato); timeout WAIT relativo e WAIT_BITSET assoluto (CLOCK_REALTIME con flag 0x100, else MONOTONIC; fix glibc2: prima assoluto trattato relativo = cond_timedwait appeso), EINTR; bitset mask non modellata (wake sveglia qualsiasi waiter, dichiarato); REQUEUE/PI ENOSYS | EAGAIN ETIMEDOUT EFAULT EINVAL ENOSYS | musl-pthread/musl-jobctl/linux-posix/glibc-pthread2 |
| 221 | fadvise64 | IMPLEMENTATA+TESTATA | advisory: nessun page-cache model da suggerire (dichiarato), fd+advice 0..5 validati | EBADF EINVAL | cat-sys/cp-sys |
| 217 | getdents64 | IMPLEMENTATA+TESTATA | max 64 entry/dir dichiarato; d_type DIR/REG/LNK/CHR, /proc e /dev listabili | EBADF ENOTDIR EINVAL | musl-userspace/linux-posix |
| 218 | set_tid_address | IMPLEMENTATA+TESTATA | ritorna tid, clear on exit |  | linux-m12 |
| 228 | clock_gettime | IMPLEMENTATA+TESTATA | REALTIME ancorato RTC+PIT (monotono non-decrescente, grana 10 ms, stesso clock degli stamp FS; puo' derivare da RTC su uptime lungo, niente clock_settime), REALTIME_COARSE troncato a 1 s, MONOTONIC/RAW/COARSE/BOOTTIME tick (niente suspend), PROCESS/THREAD CPU-time | EINVAL EFAULT | musl-time-signal/musl-review/musl-timestamps |
| 230 | clock_nanosleep | IMPLEMENTATA+TESTATA | relativo + TIMER_ABSTIME (realtime/mono/raw/coarse/boottime), overflow saturato, EINTR | EINVAL EFAULT EINTR | musl-time-signal/musl-review |
| 231 | exit_group | IMPLEMENTATA+TESTATA | tutti i thread |  | linux-posix |
| 234 | tgkill | IMPLEMENTATA+TESTATA | verifica tgid | ESRCH EPERM | musl raise/pthread |
| 247 | waitid | IMPLEMENTATA+TESTATA | P_ALL/P_PID/P_PGID, WEXITED/WSTOPPED/WCONTINUED/WNOHANG, CLD_EXITED/KILLED/STOPPED/CONTINUED, si_uid figlio (M16); EFAULT non perde lo stato; WNOWAIT EINVAL dichiarato | ECHILD EINVAL EINTR EFAULT | linux-m12/musl-jobctl |
| 257 | openat | IMPLEMENTATA+TESTATA | dirfd reali + AT_FDCWD, mode/umask | EBADF ENOTDIR ENOENT EACCES | linux-m12 |
| 258 | mkdirat | IMPLEMENTATA+TESTATA | dirfd + mode | EEXIST EBADF | linux-m12 |
| 262 | newfstatat | IMPLEMENTATA+TESTATA | dirfd, AT_EMPTY_PATH, AT_SYMLINK_NOFOLLOW vero (M14) | EBADF ENOENT | musl-userspace/linux-m12 |
| 263 | unlinkat | IMPLEMENTATA+TESTATA | dirfd, AT_REMOVEDIR | EBADF EISDIR ENOTDIR | linux-m12 |
| 265 | linkat | NON IMPLEMENTATA EPERM | niente hardlink: EPERM onesto (non ENOSYS) | EPERM | musl-userspace/linux-m12 |
| 266 | symlinkat | IMPLEMENTATA+TESTATA | symlink vero TushiFS (M14), target dangling ok | EEXIST EACCES EROFS | musl-userspace/linux-m12 |
| 267 | readlinkat | IMPLEMENTATA+TESTATA | target vero; non-link EINVAL | ENOENT EINVAL EBADF | musl-userspace/linux-m12 |
| 269 | faccessat | IMPLEMENTATA+TESTATA | dirfd, mode verificato, AT_SYMLINK_NOFOLLOW vero | EACCES ENOENT | musl-userspace/linux-m12 |
| 271 | ppoll | IMPLEMENTATA+TESTATA | con sigmask, timeout validato/cappato | EFAULT EINVAL EINTR | musl-epoll |
| 273 | set_robust_list | IMPLEMENTATA+TESTATA | memorizzata, mai percorsa (owner-death non recuperata, dichiarato); len!=24 EINVAL | EINVAL | musl-syscall/musl-pthread |
| 292 | dup3 | IMPLEMENTATA+TESTATA | O_CLOEXEC | EINVAL EBADF | linux-posix |
| 293 | pipe2 | IMPLEMENTATA+TESTATA | NONBLOCK/CLOEXEC | EINVAL | linux-posix |
| 302 | prlimit64 | IMPLEMENTATA+TESTATA | get+set veri (M13): NOFILE enforcement EMFILE, AS per-mmap, STACK memorizzato (stack main fisso dichiarato); soft>hard EINVAL, raise hard non-root EPERM, NOFILE hard>32 EINVAL; altri pid ESRCH | ESRCH EINVAL EPERM EFAULT | musl-syscall/linux-m12 |
| 264 | renameat | IMPLEMENTATA+TESTATA | dirfd reali + AT_FDCWD, stesso percorso di renameat2 flags 0 (replace, rename sul link, sticky EPERM); dirfd invalido EBADF, sorgente assente ENOENT | ENOENT EISDIR ENOTDIR ENOTEMPTY EINVAL EPERM EBADF | linux-m12 (check 49 dirfd, 185-189 AT_FDCWD/ENOENT/EBADF, hostile-fd) |
| 316 | renameat2 | IMPLEMENTATA+TESTATA | flags 0 (flags != 0 EINVAL dichiarato); rename sul link, replace symlink, sticky EPERM src/dst | ENOENT EISDIR ENOTDIR ENOTEMPTY EINVAL EPERM | musl-userspace/linux-m12 |
| 318 | getrandom | IMPLEMENTATA+TESTATA | DRBG HMAC-SHA256 (kernel/random.c): seed 256 bit RDSEED se CPUID leaf7 EBX.18, altrimenti RDRAND se leaf1 ECX.30 (classe crittografica, fiducia CPU/host dichiarata); senza RNG hardware weak-jitter TSC dichiarato NON CSPRNG (stima <=16 bit, SECURITY.md). Classe dichiarata a boot `RANDOM source=...`; stessa sorgente /dev/random/urandom/AT_RANDOM; GRND_RANDOM/NONBLOCK stessa sorgente, len>1MiB EINVAL | EINVAL EFAULT | linux-hello/musl-hardening (exit 56) |
| 326 | copy_file_range | IMPLEMENTATA+TESTATA | copia vera solo file regolari TushiFS (/dev//proc EINVAL, audit G) pread/pwrite su fd pinnati; offset NULL usa/avanza, espliciti aggiornati in place; flags!=0 EINVAL; overlap stesso inode EINVAL; append+offset esplicito EBADF; cap 1 MiB/chiamata dichiarato (short count); offset >1 GiB EFBIG, overlap overflow-free | EINVAL EBADF EISDIR EFAULT EFBIG | glibc-fileio |
| 332 | statx | IMPLEMENTATA+TESTATA | mask basic completa incl. atime/mtime/ctime veri (btime non memorizzato, fuori mask), AT_EMPTY_PATH, NOFOLLOW vero, SYNC_AS_STAT/FORCE_SYNC/DONT_SYNC accettati, stx_rdev per char dev | ENOENT EINVAL | musl-userspace/linux-m12/musl-timestamps |
| 81 | fchdir | IMPLEMENTATA+TESTATA | da fd directory | EBADF ENOTDIR EACCES | linux-m12 |
| 82 | rename | IMPLEMENTATA+TESTATA | come renameat; fd aperto sulla destinazione sostituita: EBADF (identity), fd sorgente segue il nuovo nome | ENOENT EISDIR ENOTDIR | linux-m12 |
| 86/88/265/266 | link/symlink/linkat/symlinkat | MISTA | symlink/symlinkat veri (M14); link/linkat EPERM onesto (niente hardlink) | EPERM EEXIST | musl-userspace/linux-m12 |
| 90/91/268 | chmod/fchmod/fchmodat | IMPLEMENTATA+TESTATA | owner o root, mode 12 bit (sticky; setuid mai onorato), segue link; fchmodat NOFOLLOW EOPNOTSUPP; virtuale EROFS | EPERM ENOENT EBADF EOPNOTSUPP | musl-userspace/linux-m12 |
| 92/94/260 | chown/lchown/fchownat | IMPLEMENTATA NON TESTATA | root only, EPERM per utenti; lchown/fchownat NOFOLLOW sul link (M14) | EPERM ENOENT | - |
| 98 | getrusage | IMPLEMENTATA+TESTATA | cpu time reale SELF/THREAD, CHILDREN accumulato a exit figli, resto zero dichiarato; who invalido EINVAL | EINVAL EFAULT | linux-m12 |
| 100 | times | IMPLEMENTATA NON TESTATA | tick reali | EFAULT | - |
| 116 | setgroups | IMPLEMENTATA NON TESTATA | gruppi supplementari non modellati: ENOSYS se size>0 | EPERM ENOSYS | - |
| 280 | utimensat | IMPLEMENTATA+TESTATA | timestamp TushiFS veri (tail reserved inode, immagini vecchie epoch->veri alla prima mutazione); UTIME_NOW/OMIT, AT_SYMLINK_NOFOLLOW sul link, AT_EMPTY_PATH, forma futimens path NULL; permessi Linux: espliciti owner/root EPERM, now write-o-owner EACCES, entrambi OMIT no-op; virtuale/RO EROFS; ctime mai settabile | EINVAL ENOENT EPERM EACCES EROFS EBADF EFAULT | musl-timestamps/BusyBox touch/GNU tar |
| 261/235/132 | futimesat/utimes/utime | IMPLEMENTATA+TESTATA | timeval/utimbuf veri sullo stesso percorso utimensat; futimens libc = utimensat(fd,NULL) (nessuna syscall futimens esiste; 348 non e' futimens, resta ENOSYS) | EINVAL ENOENT EPERM EACCES | musl-timestamps |
| 439 | faccessat2 | IMPLEMENTATA+TESTATA | come faccessat | EACCES ENOENT EINVAL | linux-m12 |
| 36/38 | getitimer/setitimer | IMPLEMENTATA+TESTATA | solo ITIMER_REAL; VIRTUAL/PROF EINVAL dichiarato | EINVAL EFAULT | musl-time-signal |
| 37 | alarm | IMPLEMENTATA+TESTATA | ITIMER_REAL per-processo, ritorna precedente ceil, disarmato execve/fork | - | musl-review |
| 96 | gettimeofday | IMPLEMENTATA+TESTATA | realtime RTC+tick, tz UTC dichiarato | EFAULT | musl-time-signal |
| 97/160 | getrlimit/setrlimit | IMPLEMENTATA+TESTATA | come prlimit64 | EINVAL EPERM EFAULT | musl-syscall |
| 203/204 | sched_set/getaffinity | IMPLEMENTATA+TESTATA | solo CPU 0 (SMP parziale dichiarato); mask != CPU0 esatta o size<8 EINVAL, get azzera fino a 128 byte | EINVAL ESRCH EFAULT | musl-syscall/musl-review |
| 229 | clock_getres | IMPLEMENTATA+TESTATA | tick/CPU/realtime ancorato 10 ms, REALTIME_COARSE 1 s onesti | EINVAL EFAULT | musl-time-signal/musl-review |
| 274 | get_robust_list | IMPLEMENTATA+TESTATA | head/len reali anche altro task stesso uid; uid diverso EPERM, inesistente ESRCH; azzerata a execve | ESRCH EPERM EFAULT | musl-syscall/musl-review |
| 309 | getcpu | IMPLEMENTATA+TESTATA | CPU 0 node 0 dichiarato; tcache non-NULL EINVAL | EFAULT EINVAL | musl-syscall/musl-review |
| 324 | membarrier | IMPLEMENTATA+TESTATA | QUERY ritorna 0 (nessun comando expedited supportato, onesto); resto EINVAL | EINVAL | musl-syscall |
| 334 | rseq | NON IMPLEMENTATA ENOSYS | musl non lo usa, glibc fallback | ENOSYS | musl-syscall |
| 435 | clone3 | NON IMPLEMENTATA ENOSYS | caller fallback a clone | ENOSYS | musl-syscall |

## Limiti track D dichiarati

Pool oggetti IPC/socket 32, ring stream locale 4 KiB, coda
dgram locale 4 x 1024 B, accept queue <=16, epoll 32 entry /
maxevents 128. AF_INET M17: loopback locale completo (TCP+UDP
tra processi) + esterno persistente sullo stack virtio-net
(8 connessioni TCP client, 8 endpoint UDP, ring rx TCP 8 KiB,
send stop-and-wait con retransmit, consegna in-order senza
riassemblaggio out-of-order, niente listen esterno/IPv6/
frammentazione IP). Lo stack e' polling: le connessioni
progrediscono mentre un task e' in una socket call/poll o nel
loop idle (`net_poll`). DNS userspace: musl getaddrinfo via
UDP, `/etc/resolv.conf` riscritto a ogni lease DHCP (default
seed 10.0.2.3 slirp/peer). TLS client: musl-tls con Mbed TLS
3.6.2 pinnato, verifica certificato+hostname obbligatoria
contro CA di test generata a build-time, cert wrong-host
rifiutato. Prove contro il peer harness su socket netdev
(10.0.2.2/10.0.2.3, stessi indirizzi di slirp): Internet
reale via slirp/egress NOT TESTED (sandbox blocca l'egress
UDP; vedi tests/boot_m9m10.py). File socket unix = file
regolare TushiFS (niente tipo inode socket), permessi via
modo file.

Cap strutturali dichiarati (verificati nel codice, post-audit
2026-12-26): 32 task totali, 32 fd/processo, 32 file aperti
globali, pool oggetti IPC/socket 32 globali, 32 pipe globali,
64 chiavi futex globali (wake sveglia tutti i waiter della
chiave anche se count e' minore, ritorno cappato a count;
attesa in polling a tick 100 Hz), 8 endpoint TCP client + 8
endpoint UDP, 8 memfd globali, epoll 32 entry. Memoria:
8192 frame privati/processo (32 MiB) incluse page table e
PML4 (frame MAP_SHARED/shm fuori da questo conteggio);
PROT_NONE alloca comunque un frame per pagina (niente
riserva virtuale senza backing). Segnali 1-31, RT 32-64
assenti (EINVAL). execve argv <=32 ed envp <=32 stringhe;
path risolto <=127 char (buffer 128 con NUL); PT_INTERP
<=63 byte. File TushiFS max 4.243.456 byte (4,047 MiB:
12 diretti + 1024 indiretti da 4 KiB).
