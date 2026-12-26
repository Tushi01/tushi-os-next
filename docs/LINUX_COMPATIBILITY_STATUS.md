# Linux compatibility status

Stato sincronizzato SWARM3 track B git 2.47.1 reale
integrato (rebase union) su `f905c62` track F curl HTTPS
su `350b7e3` hardening su main `6859b6f`
(=`1a91b65` SWARM3 track A timestamp +3 fix CI PR19) su
`442e894` WAYLAND2 libwayland vero su
main `24cfd08` (SWARM2 track C CPython 3.12.12 musl
statico su `4aa7c5c`, track E glibc2 su `30692cc`: track
D tool su main M17, M16 processi + audit swarm2 G + M17
networking/TLS): tabella M13-M20 in
DEVELOPMENT_STATUS.md.
Baseline: host 1103 PASS (18 suite), boot 195/0/0
(194 curl-https +1 git COMPAT-GIT-OK, NO_CURL dichiarato;
Internet reale e trasporto git remoto NOT TESTED).
Stato SWARM3 track C stack cairo/fontconfig integrato
(rebase union su `a00a587` git; GTK-prep, GTK NOT
TESTED): app nominata in LINUX_APPLICATION_MATRIX.md.
Baseline: host 1103 PASS (18 suite), boot 196/0/0
(195 a00a587 +1 check cairo COMPAT-CAIRO-OK).
SWARM3 track D installer sistema completo integrato:
baseline host 1103 PASS (18 suite), boot 197/0/0
(196 +1 check installed-linux INSTALLED-LINUX-OK).
Dettaglio syscall:
`docs/LINUX_SYSCALL_STATUS.md`. Runtime: `docs/LINUX_RUNTIME.md`.
App nominate: `docs/LINUX_APPLICATION_MATRIX.md`.

Addendum track F Wayland (integrato su main con track D IPC):
il client Wayland usa il socket AF_UNIX generico IPC verso un
listener kernel-owned su `/run/user/1000/wayland-0` (bind/listen/
accept veri, bridge kernel verso la mailbox del desktop nativo),
memfd_create + MAP_SHARED su memfd (shm nativo), SCM_RIGHTS di un
memfd tradotto in shm id; ancillary generico resta EINVAL
dichiarato. Dettaglio e prove: `docs/WAYLAND.md`. Baseline
integrata su main (M14+track C glibc): host 1026 PASS
all'integrazione, 1033 dopo audit G; boot 170/0/0, poi
171/0/0 con M16 processi (musl-jobctl) su main. `/run`+`/run/user` sono nello skeleton
FHS M14 (mkimage/installer/seed kernel, 0755 root); il kernel
crea solo `/run/user/1000` (0700 uid desktop, logind-style).

## Fatto in M12 (provato da linux-m12, exit 13, in boot test)

- **Regressione CI** run 51831626310 (boot 156/2, sessione shell):
  driver marker/event-driven con nudge su idle, F2 reinviato
  (max 6, contati/loggati; il toggle NON e' idempotente, un
  resend puo' tornare a dark e il successivo a light) fino a
  THEME-LIGHT con desktop vivo, exit reinviato solo su prompt
  fresco dopo win-gui senza RESPAWN (max 3, contati/loggati;
  rischio residuo dichiarato nel driver se il marker RESPAWN
  stesso si perde), timeout 180 s. Assert invariati.
- **execve vera**: nuova immagine caricata a parte e commit solo
  a successo (rollback totale su ENOENT/ENOEXEC/EACCES/EFAULT,
  con fd offset/handler/cwd/umask/thread fratelli intatti),
  stesso pid/tgid, argv/envp/auxv del chiamante, PT_INTERP
  ld-tushi, fd ereditati meno FD_CLOEXEC (offset condiviso),
  cwd/umask/uid/gid e maschera+pending preservati, **caps
  azzerate al commit** (grant di spawn, mai attraverso exec;
  NO_NEW_PRIVS vero e rispettato), handler catturati reset a
  SIG_DFL, SIG_IGN mantenuto. De-exec: gate atomico clone/fork
  (EAGAIN durante exec, exec EAGAIN se creazione in volo, prima
  di toccare nulla), check non-leader prima del mutex staging,
  re-scan SIGKILL ogni tick e attesa senza timeout (niente
  EAGAIN dopo aver ucciso alcuni thread). Exec da non-leader e
  con fb/shm: ENOSYS dichiarato. Setuid bit memorizzabile da M14 ma mai onorato a exec:
  nessuna escalation possibile.
- **cwd condivisa tra thread + dirfd reali**: path relativi,
  `.`/`..` normalizzati (clamp root), openat/mkdirat/unlinkat/
  newfstatat/faccessat/renameat/fchmodat/readlinkat/statx su
  dirfd veri, AT_EMPTY_PATH, getcwd/chdir/fchdir con permessi.
  La cwd porta identita inode+generation rivalidata a resolve/
  getcwd: dir sostituita da rename, rimossa+ricreata o rename
  sopra che sfonda 128 byte = ENOENT esplicito, mai redirect
  silenzioso. chdir/umask da un thread muovono tutto il
  processo (semantica CLONE_FS sempre attiva).
- **FS**: rename/renameat/renameat2 (replace in-place del
  dirent destinazione, mai unlink prima: NOSPC non perde dst;
  non-replace con pre-check spazio e dirent nuovo prima del
  vecchio; finestre crash senza journaling dichiarate in
  tushifs.h), truncate/
  ftruncate, fsync/fdatasync (flush device), umask+mode di
  creazione, statx (mask basic completa con atime/mtime/ctime veri, btime fuori mask), utimensat/futimens/utimes/utime veri con permessi Linux, timestamp TushiFS reali (relatime, realtime ancorato RTC+PIT monotono 10 ms),
  readlink (symlink veri da M14, vedi sotto), link EPERM onesto,
  chmod/fchmod/fchmodat, chown root-only, faccessat con mode
  verificato (fix audit), pwrite senza muovere l'offset (fix
  dichiarato M11), open O_CREAT mode 0 riesce come Linux.
- **Processi/segnali/thread**: waitid con siginfo, prctl
  (name/dumpable/no_new_privs), arch_prctl GS, getgroups,
  prlimit64 get reale (set ENOSYS), SIGINT/TERM/ABRT/CHLD con
  handler, rt_sigsuspend, 4 thread futex mutex+barrier con
  contatore esatto 20000 e join clear_tid.
- **Memoria**: madvise DONTNEED reale su arena anonima, mremap
  shrink/grow MAYMOVE con copia, munmap parziale provato con
  SIGSEGV sul buco. (A chiusura M12 MAP_SHARED era ENOSYS;
  poi MAP_FIXED in M13, MAP_SHARED su memfd in M20 e su
  file regolare vero + shm POSIX in M16 processi.)

## Fatto in M13 (provato da app musl nominate in boot test)

- **musl vera statica e dinamica**: 8 app statiche (exit 31-38,
  musl-review = regressioni review M13), 4 dinamiche via
  ld-musl reale (41-44) + static-PIE (45) + interp load_min
  != 0 (47, AT_BASE=bias),
  libreria propria DT_NEEDED/RUNPATH, dlopen/dlsym/dlclose,
  TLS exe+.so, ctor/dtor. Matrice: LINUX_APPLICATION_MATRIX.md.
- **PT_INTERP generalizzato**: path VFS validato, ENOENT/EACCES/
  ENOEXEC negativi provati (6 fixture), auxv completa
  (AT_BASE/PHDR/ENTRY/SECURE/HWCAP/CLKTCK/FLAGS/RANDOM).
- **Kernel per musl**: MAP_FIXED/NOREPLACE (arena+brk, fixed
  alto non avvelena plain mmap), CLONE_FILES fd table
  condivisa serializzata (mutex per-processo + pin refcount),
  clone posix_spawn con SETTID pre-validato, madvise MADV_FREE,
  prlimit set vero (NOFILE su dup/F_DUPFD, AS su mremap/brk),
  affinity CPU0 con mask validata, robust list (altro task
  stesso uid, azzerata a execve), gettimeofday/clock_getres/
  CPU-time/COARSE/BOOTTIME, clock_nanosleep ABSTIME saturato,
  alarm/getitimer/setitimer per-processo, membarrier QUERY=0,
  rseq/clone3 ENOSYS espliciti, log rate-limited.
- Toolchain musl-tools in CI e locale; nessun blob musl nel
  repo (copia da toolchain a build time con prerequisiti
  anti-stale + `make musl-verify`, MIT completa in
  THIRD-PARTY.md e in release). Baseline a chiusura M13:
host 969, boot 162 (storico; corrente 1037/182).
- **BusyBox 1.37.0 reale** (tarball ufficiale pinnato
  SHA-256, GPL-2.0 in THIRD-PARTY.md, statico musl 247600 B,
  ash + applet, 26 nomi `--list`): dispatch argv[0] e script
  applet su file veri
  nel self-test M6, exit 48, `COMPAT-BUSYBOX-OK`, zero ENOSYS
  da BusyBox. Matrice per-applet in
  LINUX_APPLICATION_MATRIX.md. Fix guidato: fd chiusi
  all'exit non al reap (deadlock command substitution ash);
  exit_group multithread chiude all'ultimo reap, dichiarato.
  Integrazione su main (fuzz hardening + Lua/SQLite,
  boot 164, host 979): baseline boot 165 con il check
  BusyBox; integrazione M14 successiva: host 996, boot 166;
  integrazione track C glibc: boot 168; integrazione
  Wayland finale: host 1026, boot 170; M16 processi main:
  boot 171; audit G integrato: host 1033, boot 171; M17
  networking/TLS integrato: host 1037, boot 181; SWARM2
  track D tools integrato: host 1037, boot 182; WAYLAND2
  libwayland vero integrato su candidato tools: host 1058,
  boot 184; glibc2+CPython su main: host 1040, boot 185;
  WAYLAND2 re-integrato su main 24cfd08: host 1061,
  boot 187; SWARM3 track A timestamp integrato su
  442e894: host 1081, boot 188; SWARM2 track E hardening
  integrato su 1a91b65: host 1100, boot 189; rebase union
  su main 6859b6f (+3 relatime): host 1103, boot 189;
  SWARM3 track F curl HTTPS integrato su 350b7e3:
  host 1103, boot 194; SWARM3 track B git integrato su
  f905c62: host 1103, boot 195; SWARM3 track C
  cairo/fontconfig integrato su a00a587: host 1103,
  boot 196 (GTK NOT TESTED).

## Fatto in track D IPC/epoll/socket (base M13 `fee81f5`)

- **epoll/eventfd/timerfd/signalfd/select/pselect/poll/ppoll**:
  veri, provati da musl-epoll (exit 48): ET/ONESHOT/MOD/DEL,
  target pipe/socket/eventfd/timerfd/signalfd, target chiuso
  fuori dal set, timer mono/realtime ABSTIME+intervallo,
  signalfd consuma pending del thread-group.
- **AF_UNIX stream+dgram**: bind su path VFS (file creato
  0777&~umask, permessi connect verificati, unlink+rebind) e
  abstract, connect/accept/fork peer, shutdown/EPIPE,
  sendto/recvfrom con source path, MSG_TRUNC, EMSGSIZE >1024.
  Provato da musl-unix (exit 49).
- **AF_INET TCP/UDP loopback**: bind effimera/loopback,
  connect/accept/fork, opzioni (REUSEADDR/TYPE/ERROR/RCVTIMEO/
  TCP_NODELAY), nonblocking EAGAIN, UDP connected
  ECONNREFUSED, sendmsg/recvmsg iov. Provato da musl-inet
  (exit 50). M17: TCP/UDP esterni persistenti sopra virtio-net
  (connect blocking/nonblock, refused/RST/timeout veri, opzioni
  complete, ICMP refused su UDP connected), DNS musl
  getaddrinfo via UDP con resolv.conf da lease DHCP, TLS
  client Mbed TLS 3.6.2 con verifica certificato+hostname
  (wrong-host rifiutato). Provato da musl-net (exit 53) e
  musl-tls (exit 54) contro il peer harness su socket netdev
  (10.0.2.2/10.0.2.3); Internet reale/slirp egress NOT TESTED
  (sandbox), listen esterno/IPv6 NOT TESTED/non implementati.

## Fatto in M14 (provato da musl-userspace exit 46 in /usr/bin)

- **FHS**: /bin /usr/bin /usr/lib /lib /etc /tmp (1777 sticky)
  /var /var/tmp /dev /proc /run /run/user /home /root (0700)
  creati da
  mkimage, dall'installer e dal seed kernel a mount (upgrade
  immagini vecchie, mai sovrascrive file esistenti).
  /etc/passwd+group (root + tushi 1000, niente hash/login),
  /etc/resolv.conf (seed nameserver 10.0.2.3 slirp/peer,
  riscritto a ogni lease DHCP con il DNS del lease, M17),
  symlink /etc/mtab->/proc/mounts,
  /usr/bin/sh->../../bin/sh, /usr/lib/libc.so->../../lib/libc.so.
- **/dev virtuale** (overlay VFS, namespace read-only EROFS):
  null (EOF/discard), zero (zeri/discard), full (zeri in
  lettura, ENOSPC in scrittura), random/urandom (stesso DRBG HMAC-SHA256 di getrandom:
  seed RDSEED/RDRAND se CPUID li dichiara, altrimenti
  weak-jitter dichiarato NON CSPRNG, SECURITY.md), tty =
  console seriale COM1 (stesso ring/lock di fd 0/1/2,
  TIOCGWINSZ 80x24, FIONREAD, O_NONBLOCK; niente termios:
  TCGETS ENOTTY, isatty vero (musl sonda TIOCGWINSZ), TCGETS ENOTTY, dichiarato). Major/minor Linux,
  st_rdev vero, DT_CHR in getdents, fsync char EINVAL,
  ftruncate/truncate device no-op, poll/pread/pwrite reali.
- **/proc virtuale** da stato kernel vero: self->pid (symlink,
  readlink/lstat), <pid>/cmdline (argv NUL-joined come
  caricato, ereditato fork, sostituito execve), stat (ordine
  campi Linux; utime=cpu_ticks, threads, vsize/rss da frame
  posseduti; pgrp/session/tty/stime/starttime 0 dichiarati,
  non tracciati), status (Name/State/Pid/PPid/Uid/Gid/
  Threads/VmRSS), meminfo (MemTotal RAM, MemFree frame liberi,
  Available=Free, Buffers/Cached/Swap 0 veri: niente cache ne'
  swap), cpuinfo (CPUID via hwinfo, per CPU online), uptime
  (tick PIT + idle task), version, mounts (rw/ro root vero).
  Contenuto snapshot a open (Linux rigenera a read, dichiarato),
  ls /proc con d_type (self DT_LNK, pid DT_DIR), cwd/dirfd in
  /proc e /dev funzionano.
- **Symlink veri** in TushiFS (inode type 3, target come
  contenuto, perms 0777): risoluzione component-wise nel VFS
  con check execute sugli ancestors anche dopo splice, loop
  ELOOP a 40, O_NOFOLLOW ELOOP, lstat/readlink/readlinkat,
  symlink/symlinkat, dangling (stat ENOENT, O_CREAT crea il
  target, O_EXCL EEXIST via lstat), dir symlink traversati,
  chdir fisico, rename/unlink sul link, exec e PT_INTERP
  attraverso link, faccessat/newfstatat/statx NOFOLLOW,
  lchown sul link, fchmodat NOFOLLOW EOPNOTSUPP. Hard link
  restano EPERM onesto.
- **Sticky bit**: perms 12 bit in TushiFS (setuid/setgid
  memorizzati ma MAI onorati a exec, dichiarato: nessuna
  escalation, AT_SECURE=0), sticky imposto su unlink/rename
  (provato contro file root in /tmp), mkdir/chmod 01777.
- Baseline integrata su main pre-glibc: host 996 (979+17),
  boot 166/0/0 (165+1 check musl-userspace), 16 suite host.

## Fatto in track C glibc (base M13 `fee81f5`, integrata su main M14)

- **glibc reale dinamica**: app nominate glibc-hello/fileio/
  pthread (exit 51-53) compilate non modificate con gcc host
  contro glibc 2.39, eseguite via ld-linux-x86-64.so.2 +
  libc.so.6 reali copiati dall'host a build time in
  `/lib64/` + `/lib/x86_64-linux-gnu/` (nessun blob nel repo,
  `make glibc-verify` anti-stale, licenze THIRD-PARTY.md).
  Symbol versioning/IFUNC/TLS DTV/RELRO di ld-linux in ring 3;
  uname `TushiOS 0.14.0 x86_64` assertito (coerente BusyBox).
- **Stretch sistema**: `/usr/bin/sed` e `/usr/bin/grep` host
  NON modificati (con libacl/libselinux/libpcre2) su
  `/etc/motd`, exit 0; statfs/sigaltstack ENOSYS con fallback
  provato, sendfile ENOSYS dichiarato.
- **Kernel per glibc**: mmap MAP_DENYWRITE/EXECUTABLE/LOCKED
  accettati (copia privata, deny-write non modellato), mincore
  vero (walk PTE), copy_file_range vero (offset NULL/espliciti,
  overlap EINVAL overflow-free, >1 GiB EFBIG, cap 1 MiB/call).
- Baseline integrata glibc: host 996, boot 168/0/0 (166+2 check
  glibc); Wayland: host 1026, boot 170/0/0; M16 processi:
  boot 171/0/0; audit swarm2 G integrato: host 1033,
  boot 171/0/0; M17 networking/TLS integrato: host 1037,
  boot 181/0/0; SWARM2 track D tools integrato: host 1037,
  boot 182/0/0; SWARM2 track E glibc2 integrato: host
  1040, boot 184/0/0; SWARM2 track C CPython integrato su
  glibc2: host 1040, boot 185/0/0; WAYLAND2 libwayland
  vero integrato su main CPython: host 1061, boot
  187/0/0, 17 suite host; SWARM3 track A timestamp
  integrato su 442e894: host 1081, boot 188/0/0; SWARM2
  track E hardening integrato su 1a91b65: host 1100, boot
  189/0/0; rebase union su main 6859b6f (+3 relatime):
  host 1103, boot 189/0/0; SWARM3 track F curl HTTPS
  integrato su 350b7e3: host 1103, boot 194/0/0; SWARM3
  track B git integrato su f905c62: host 1103, boot
  195/0/0; SWARM3 track C cairo/fontconfig integrato
  su a00a587: host 1103, boot 196/0/0; CI ubuntu-24.04
  installa
  esplicitamente libc6/sed/grep/libpcre2-8-0/libacl1/
  libselinux1 + curl/openssl/bzip2 (fetch Mbed TLS + CA di
  test M17) + xz-utils/binutils (fetch sorgenti pinnate
  make/tar/gzip/curl track D) + pkg-config/gperf/unzip
  (build stack cairo/fontconfig track C) in tutti i job
  che buildano l'immagine.

## Fatto in M16 processi (provato da musl-jobctl exit 54)

- **Gruppi/sessioni**: pgid/sid veri per task (ereditati
  fork/spawn da utente, propri per spawn da init),
  setpgid/getpgrp/setsid/getpgid/getsid con regole Linux
  (session leader EPERM, figlio exec EACCES, gruppo target
  stessa sessione). /proc stat pgrp/session/stato T veri.
- **Job control**: SIGSTOP/SIGTSTP/SIGTTIN/SIGTTOU con
  default fermano davvero tutto il thread-group (scheduler
  non seleziona task fermati, stato sottostante conservato);
  handler/ignore/blocked con semantica POSIX, SIGCONT
  riprende anche bloccato/ignorato e scarta stop pendenti,
  SIGKILL uccide un fermato, SIGCHLD al padre su
  exit/stop/cont. kill pid 0/-1/<-1 per gruppo.
  wait4 WUNTRACED/WCONTINUED + pid 0/<-1, waitid P_PGID +
  WSTOPPED/WCONTINUED (CLD_STOPPED/CONTINUED), status
  riportati una volta, EFAULT non li perde (peek/commit).
- **Tty**: foreground group console via TIOCGPGRP/TIOCSPGRP
  (tcgetpgrp/tcsetpgrp), lettura background /dev/tty e
  console = SIGTTIN (EIO se bloccato/ignorato), tcsetpgrp
  da background = SIGTTOU se non bloccato/ignorato. Niente
  termios/TOSTOP (TCGETS ENOTTY): scritture background non
  generano SIGTTOU, dichiarato. Gruppo fg morto si
  disclama da solo; task nativi non job-controlled.
- **MAP_SHARED file vero + shm POSIX**: page cache kernel
  per (path,inode) rivalidato via fd pinnato, frame
  condivisi tra processi e a fork (stessi VA), writeback
  msync/munmap/exec/exit cappato alla size corrente.
  shm_open/shm_unlink musl (/dev/shm/<nome>) rediretti su
  file reale /tmp/.shm-<nome> con mode/O_EXCL veri.
  Futex process-shared (senza FUTEX_PRIVATE_FLAG, chiave
  frame fisico) + pthread mutex PTHREAD_PROCESS_SHARED
  provati tra processi. Limiti dichiarati sotto.

## Fatto in SWARM2 track E glibc2 (base 294669c, 2026-12-26)

- **Piu' binari sistema Ubuntu non modificati** (copie
  build-time verificate, librerie reali): ls/cat/cp/mkdir/
  rm/head/wc (coreutils) + mawk, exit 0 assertiti in m6
  (sequenza mkdir/cp/cat/mawk/rm in /home, output marker in
  boot_test). Scelti per dipendenze: sort escluso dichiarato
  (libcrypto 5,3 MiB > spazio libero disco 16 MiB), gawk
  escluso (readline/mpfr/gmp/tinfo/sigsegv, mawk usa libm).
- **dlopen + NSS files** (glibc-dlopen exit 54): dlopen
  libglibctest.so locale (ctor/TLS/dlsym/dladdr/dlclose),
  libm.so.6 per soname, getpwnam/getpwuid/getgrnam via
  libnss_files.so.2 host + /etc/nsswitch.conf files su
  /etc/passwd+group reali.
- **Locale C.UTF-8** reale da /usr/lib/locale/C.utf8/LC_*
  host (setlocale/CODESET/multibyte assertiti).
- **Gap ENOSYS track C chiusi**: statfs/fstatfs veri
  (geometria TushiFS, inode liberi contati), sigaltstack
  vero per-thread con delivery SA_ONSTACK, sendfile vero
  file->file/pipe (glibc-syscall exit 55).
- **pthread avanzato** (glibc-pthread2 exit 56): barrier,
  rwlock, spinlock, once, key+dtor, sem, ricorsivo,
  trylock, timedwait, cancel.
- Baseline su base vecchia 294669c: host 1029 (1026+3
  inode_counts), boot 172/0/0 (170+2 check glibc2);
  integrato su 30692cc (tools/M17): host 1040 (1037+3),
  boot 184/0/0 (182+2), gate CI 1040/184; CI installa
  anche coreutils/mawk/libattr1. Sopra questa base (main
  4aa7c5c) integrato CPython track C: host 1040, boot
  185/0/0, gate CI 1040/185.

## Limiti dichiarati (non fake)

glibc provata solo per app nominate track C+E (hello/fileio/
pthread/dlopen/syscall/pthread2 exit 51-56 via ld-linux
reale + sed/grep/ls/cat/cp/mkdir/rm/head/wc/mawk di sistema
non modificati exit 0 sulle invocazioni nominate, dettaglio
LINUX_RUNTIME.md e LINUX_APPLICATION_MATRIX.md); TCP/UDP/DNS/
TLS esterni provati vs peer harness (M17, musl-net/musl-tls),
Internet reale/slirp egress NOT TESTED, listen TCP esterno
assente (IP esterno EOPNOTSUPP; wildcard 0.0.0.0 riesce ma
irraggiungibile dall'esterno in silenzio, limite noto); niente hardlink
(EPERM), /proc senza self/exe, self/fd, self/maps, self/environ
(ENOENT onesto), snapshot proc a open, tty senza termios (isatty
vero (musl sonda TIOCGWINSZ), TCGETS ENOTTY),
namespace /proc+/dev read-only (EROFS, niente mknod),
setuid/setgid memorizzati mai onorati, job control parziale M16 (niente termios/TOSTOP, niente
controlling-tty per sessione ne' SIGHUP a gruppo orfano,
stop solo personality Linux, WNOWAIT EINVAL),
SA_RESTART (EINTR), COW (fork eager), MAP_SHARED|ANON e
MAP_SHARED|FIXED ENOSYS (MAP_FIXED privato implementato),
MAP_SHARED solo file regolari max 4MiB, cap 8 = solo
mapping MAP_SHARED file/processo, munmap shared solo whole-mapping, oltre
EOF zeri invece di SIGBUS, read/write non coerenti con
pagine shared dirty fino a writeback, shm in /tmp persiste
a reboot e /dev/shm non listabile, niente birth time,
gruppi supplementari, euid separato,
getrandom/AT_RANDOM da DRBG con forza condizionale alla
sorgente seed (RDSEED/RDRAND crittografica dichiarata,
weak-jitter NON CSPRNG senza RNG hardware: SECURITY.md), fd max
32, path max 127, execve
argv/envp max 32+32 stringhe / 8 KiB totali, ioctl termios
TCGETS = ENOTTY (isatty vero (musl sonda TIOCGWINSZ), TCGETS ENOTTY sulla seriale), fd aperto su file
unlinkato o su destinazione sostituita da rename: identity
check EBADF (Linux continuerebbe a leggere; l'fd sorgente di
un rename invece segue il nuovo nome, come la cwd rinominata
entro i 128 byte). De-exec aspetta indefinitamente i thread
fratelli SIGKILLati: un thread parcheggiato in un wait kernel
non interrompibile ritarderebbe l'exec invece di farlo
fallire a meta'.
