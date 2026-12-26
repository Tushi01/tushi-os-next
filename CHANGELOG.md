# Changelog — Tushi OS NEXT

## SWARM3 track B git: integrazione su f905c62 (2026-12-26)
- Rebase --onto f905c62 (curl-https su 350b7e3 hardening
  su main 6859b6f = timestamps+3 fix CI PR19/WAYLAND2/
  CPython/glibc2/tools/M17) da 2c6c3a7, conflitti union:
  tests/boot_test.py (check git + fail_excerpt nuova base),
  ci.yml/CHANGELOG/TESTING/DEVELOPMENT_STATUS/
  LINUX_COMPATIBILITY_STATUS/COMPAT-LINUX/
  LINUX_SYSCALL_STATUS (baseline e sezioni entrambe
  preservate); nessuna feature/test/assert perso
  (+1 check boot, +0 host).
- disk.img 48 MiB (da integrazione precedente: a 32 MiB
  con git 3.956.824 B + curl-https restavano 775/8126
  blocchi liberi ~3,0 MiB, troppo pochi per le scritture
  self-test; a 48 MiB 4839/12190 liberi). Nessun test
  asserisce la dimensione.
- Baseline: host 1103 PASS/0 FAIL 18 suite (track B +0
  host), boot 195/0/0 (194 base +1 check git).
- Prove locali integrazione: test-host completo e boot
  QEMU mirato disco M6 con marker GIT-*/COMPAT-GIT-OK
  (dettaglio TESTING.md); suite boot completa 195 NOT
  TESTED in locale, gate CI.
- Limiti: trasporto git http/https/ssh, clone/fetch/push
  remoti, template/dashed/hook, pack/gc, worktree/
  submodule, repo SHA-256 NOT TESTED; Internet reale e
  hardware reale NOT TESTED.

## SWARM3 track F curl HTTPS: integrazione su 350b7e3 (2026-12-26)
- Rebase --onto 350b7e3 (hardening su main 6859b6f =
  timestamps+3 fix CI PR19/WAYLAND2/CPython/glibc2/tools/
  M17) da 824c5bd, conflitti union:
  Makefile (deps/immagine python + curl-https-test.sh/CA
  test), ci.yml/CHANGELOG/ROADMAP/TESTING/
  DEVELOPMENT_STATUS/THIRD-PARTY (baseline e sezioni
  entrambe preservate); nessuna feature/test/assert perso.
  Exit 55 curl-https (scenario M17) e musl-timestamps
  (self-test M6) in scenari distinti, marker univoci.
- Baseline: host 1103 PASS/0 FAIL 18 suite (track F +0
  host), boot 194/0/0 (189 base +5 check curl-https).
- Prove locali integrazione: test-host completo 1103/0
  (parser CI), build esp+disk rc=0, boot mirato M17
  15/15 PASS (musl-net 53, musl-tls 54, curl-https GET
  verificato + wrong-host/CA non fidata/bundle default
  rifiutati exit 60, script exit 55, nessun FAIL/panic).
  Suite boot completa 194 NOT TESTED in locale, gate CI.
- Limiti: Internet reale/slirp egress NOT TESTED (solo
  peer TLS locale), redirect/auth/cookie/proxy/HTTP2
  NOT TESTED, hardware reale NOT TESTED.

## SWARM3 track F: curl HTTPS vero (mbedTLS + CA Mozilla, 2026-12-26)
- curl 8.11.1 statico musl rebuild `--with-mbedtls` contro
  Mbed TLS 3.6.2 (stesso pin M17, verificato in build-tools.sh:
  versione diversa = failure), niente zlib/brotli/zstd/psl/
  idn2/nghttp2, HTTP/1.1. CA bundle Mozilla
  cacert-2026-12-03.pem (113 cert) pinnato + SHA-256 da
  sidecar ufficiale, in `/etc/ssl/certs/ca-certificates.crt`,
  default compilato `--with-ca-bundle`.
- Prova in-guest vs peer TLS locale harness M17
  (`/etc/curl-https-test.sh`, exit 55, +5 check boot):
  HTTPS GET peer.test:18086 con `--cacert` CA di test
  build-time: 200 + body esatto, verifica catena+hostname;
  wrong-host (:18087) e CA non fidata rogue (:18088)
  rifiutati exit 60; bundle Mozilla default rifiuta la CA di
  test exit 60. Verifica mai disattivata (niente `-k`).
- Limiti: **Internet reale/slirp egress NOT TESTED** (solo
  peer locale); CA di test (solo cert pubblico) in immagine
  fuori dal bundle default per l'harness; redirect/auth/
  cookie/proxy/HTTP2 NOT TESTED. Baseline integrazione su
  350b7e3: host 1103, boot 194/0/0 (189+5; su base
  originaria 30692cc era 187/0/0 = 182+5, host 1037).

## SWARM3 track A: timestamp FS veri (integrato su 442e894, 2026-12-26)
- atime/mtime/ctime reali TushiFS nel tail reserved
  dell'inode (immagini vecchie epoch->veri al primo tocco),
  realtime ancorato RTC+PIT monotono, utimensat/futimens/
  utimes/utime veri con permessi Linux (esplicito
  owner-only, UTIME_NOW write-o-owner), stat/statx con
  tempi (btime fuori mask, niente birth time dichiarato),
  relatime, mtime genitore, rename ctime.
- Prove nominate: musl-timestamps exit 55
  (MUSL-TIMESTAMPS-OK), BusyBox touch (-t/-r/now), GNU
  make rebuild-by-mtime vero in-guest (touch sorgente ->
  rebuild selettivo, senza -> up-to-date), GNU tar restore
  mtime senza -m.
- Integrazione union (rebase --onto 442e894 30692cc) su
  WAYLAND2 libwayland vero su main `24cfd08` (CPython su
  glibc2 su tools/M17): conflitti Makefile (lista
  MUSL_STATIC) e ci.yml/TESTING/docs risolti union,
  nessuna feature/test/assert perso (boot check 88+1=89).
  Baseline union: host 1081 PASS (1061 base +20 timestamp),
  boot 188/0/0 (187 base +1 timestamps).
- Prove locali integrazione: host completo 1081 PASS/0
  FAIL 17 suite (parser CI, WAYLAND-HOST 52), build
  completa rc=0, boot QEMU mirato M6 completo
  (MUSL-TIMESTAMPS-OK, BUSYBOX-TOUCH-*, TOOLS-MAKE-MTIME/
  REBUILD/UPTODATE2, TOOLS-TAR-MTIME, COMPAT-PYTHON-OK,
  GLIBC-SYSCALL/PTHREAD2, COMPAT-GLIBC2-SYS-OK, nessun
  FAIL/panic) + secondo boot stesso disco (PERSIST-OK,
  SQLITE-PERSIST-OK, MUSL-TIMESTAMPS-OK) + sessione shell
  wayland-real (globals n=7, clipboard tushi-clip-42,
  resize, input key=30, restore, LIBWAYLAND-DONE).
  Suite boot completa 188 NOT TESTED in locale, gate CI.
- Limiti: niente birth time, mount read-only senza
  scritture atime, niente journaling TushiFS, hardware
  reale NOT TESTED.

## WAYLAND2: libwayland vero (integrato su main 24cfd08, 2026-12-26)
- Client upstream libwayland-client 1.22.0 + xdg-shell
  (wayland-protocols 1.32) + libffi 3.4.4 vendored pinned
  (MIT, docs/THIRD-PARTY.md), musl statico
  /bin/musl-wayland-real exit 41, oltre al client grezzo
  musl-wayland exit 39. Nessun claim GTK/Qt/Firefox.
- Server: wl_output v4, wl_subcompositor (una subsurface
  sync/desync), wl_data_device_manager clipboard (selection
  + pipe fd), wl_seat v7 con keymap xkb via fd shm
  server->client, xdg opcode corretti (get_xdg_surface 2,
  pong 3), set/unset_maximized onorati con configure
  resize/restore.
- Kernel: SCM_RIGHTS multi-fd (max 4/cmsg, libwayland li
  raggruppa) memfd+pipe solo su bridge Wayland, fd
  server->client (keymap/clipboard) con ancillary ordinato
  prima dei byte; union con audit G: unqueue anche su
  send 0 byte (niente leak coda SCM), title sanitised.
- Prova su candidato tools 30692cc: host 1058 PASS/0 FAIL
  17 suite (1037+21, WAYLAND-HOST 52), build completa
  rc=0, boot QEMU mirato shell: globals n=7, output
  1280x800 keymap=ok, clipboard tushi-clip-42, resize
  1264x620, input key=30, restore 480x320, screendump
  magenta 376197/cyan 376382/yellow 14476.
- Integrazione union (rebase --onto) su main `24cfd08`
  (SWARM2 track C CPython su glibc2 `4aa7c5c` su tools
  `30692cc`): conflitti ci.yml/TESTING/docs risolti union,
  nessuna feature/test perso. Baseline union: host 1061
  PASS (1040 main +21 wayland2), boot 187/0/0 (185 main
  +2 wayland2). Prove locali integrazione: host completo
  1061 PASS/0 FAIL 17 suite (parser CI), build completa
  rc=0, boot QEMU mirato M6 (COMPAT-PYTHON-OK,
  COMPAT-TOOLS-OK, GLIBC-DLOPEN-OK, GLIBC-SYSCALL-OK,
  nessun panic) + sessione shell wayland-real (globals
  n=7, output 1280x800 keymap=ok, clipboard
  tushi-clip-42, resize 1264x620, input key=30, restore
  480x320, LIBWAYLAND-DONE, screendump magenta
  376192/cyan 376375/yellow 14476). Suite boot completa
  187 NOT TESTED in locale (contesa swarm), gate CI.
- Limiti: toolkit/client terzi, xkbcommon guest, popup/
  drag&drop/touch/axis, >1 subsurface, clipboard
  cross-client in boot, hardware reale NOT TESTED.

## SWARM2 track C: CPython reale musl (integrato su main glibc2 4aa7c5c, 2026-12-26)
- CPython 3.12.12 ufficiale non modificato, statico musl,
  tarball pinnato SHA-256+MD5 (`tests/linux-compat/python/`,
  niente blob nel repo, PSF in docs/THIRD-PARTY.md); moduli
  essenziali built-in via Setup.local (niente dlopen,
  dichiarato), stdlib subset (69 file) in
  `/usr/lib/python312.zip`.
- Prova M6 `/bin/python3 /usr/share/python/selftest.py`
  exit 54, `COMPAT-PYTHON-OK`: core/json/re/os-io/math/
  hashlib/random/datetime/collections, subprocess BusyBox.
- Kernel guidato: stack main 32->256 KiB, proc_track riusa
  slot liberi, warmup exec +2 MiB (immagini >2 MiB).
- Integrazione union (rebase --onto) su main `4aa7c5c`
  (glibc2 track E su tools/M17 `30692cc`): conflitti
  ci.yml/Makefile/TESTING/docs risolti union, nessuna
  feature/test perso. disk.img resta 32 MiB: 2083/8126
  blocchi liberi (~8,1 MiB, mkimage 2026-12-26).
- Baseline union: host 1040 PASS (verificato locale, 17
  suite, 0 FAIL), boot 185/0/0 (184 glibc2/tools/M17 +1
  check CPython). Boot mirato locale (contesa swarm):
  COMPAT-TOOLS-OK, PYTHON-*/COMPAT-PYTHON-OK (python3
  exit 54), GLIBC-DLOPEN-OK exit 54, GLIBC-SYSCALL-OK
  exit 55; suite boot completa 185 NOT TESTED in locale
  (timeout mirato durante glibc-pthread2), gate CI. Limiti in matrice (dlopen assente,
  shrink Py_Finalize, installer non copia python3/zip).

## SWARM2 track E glibc2 integrato su tools/M17 (30692cc, 2026-12-26)
- Rebase union dei 6 commit glibc2 (base vecchia 294669c) su
  30692cc (track D tool su main M17): conflitti ci.yml
  (pacchetti union), fs/vfs.c (resolv.conf M17 + nsswitch
  glibc), docs (matrice/stato/syscall union, futex
  process-shared M16 + WAIT_BITSET assoluto glibc2).
  Nessuna feature/test perso, nessun assert indebolito.
- Baseline union: host 1040 PASS (1037+3 inode_counts),
  boot 184/0/0 (182+2 check glibc2). disk.img resta 32 MiB:
  3490/8126 blocchi liberi con binari glibc2 inclusi.
- Dettaglio track nella sezione glibc2 sotto.

## SWARM2 track E glibc2 (base 294669c, 2026-12-26)
- Binari sistema Ubuntu NON modificati aggiunti (copie
  build-time verificate, librerie reali): ls/cat/cp/mkdir/
  rm/head/wc (coreutils) + mawk exit 0 in self-test M6
  (sequenza mkdir/cp/cat/mawk/rm in /home); sort escluso
  dichiarato (libcrypto 5,3 MiB > spazio libero disco
  16 MiB), gawk escluso per dipendenze (mawk+libm scelto).
- glibc-dlopen exit 54: dlopen libglibctest.so (ctor/TLS/
  dlsym/dladdr/dlclose) + libm per soname, NSS files
  getpwnam/getpwuid/getgrnam via libnss_files host.
- glibc-syscall exit 55: statfs/fstatfs, sendfile,
  sigaltstack veri (gap ENOSYS track C chiusi) + locale
  C.UTF-8 reale da /usr/lib/locale/C.utf8 host.
- glibc-pthread2 exit 56: barrier/rwlock/spin/once/key+dtor/
  sem/ricorsivo/trylock/timedwait/cancel.
- Kernel: syscall 40/131/137/138, delivery SA_ONSTACK,
  fd_write_kernel, tushifs_inode_counts. Baseline: host
  1029 (1026+3), boot 172 (170+2 check glibc2).
## SWARM3 track B: git reale musl (2026-12-26)
- git 2.47.1 (GPL-2.0-only) + zlib 1.3.1 (licenza zlib) non
  modificati, statici musl, sorgenti ufficiali pinnate +
  SHA-256 (`tests/linux-compat/git/`, niente blob nel repo,
  licenze in docs/THIRD-PARTY.md). Config minima dichiarata:
  singolo binario builtin-only, NO_CURL/NO_EXPAT/
  NO_OPENSSL/NO_GETTEXT/NO_ICONV/NO_PERL/NO_PYTHON/
  NO_TCLTK, NO_REGEX=NeedsStartEnd (regex bundled).
- Prova M6 `/etc/git-test.sh` exit 55, `COMPAT-GIT-OK`:
  init/config user/add/commit/log/status pulito/diff/
  branch/checkout/merge fast-forward/fsck su repository
  vero TushiFS, clone https rifiutato (NO_CURL).
- Kernel: nessun fix syscall, zero ENOSYS da git; warmup
  scratch exec pre-crea entrambi i PT per finestra
  (EXEC_IMAGE_MAX 4 MiB): git prima main image >2 MiB,
  il 2o PT allocato alla prima exec sembrava leak 1 frame
  all'accounting esatto M6.
- Limiti: trasporto http/https/ssh, clone/fetch/push
  remoti, template/dashed/hook, pack/gc, worktree/
  submodule, repo SHA-256 NOT TESTED. Matrice:
  docs/LINUX_APPLICATION_MATRIX.md.
- Baseline: integrazione su f905c62 host 1103 PASS,
  boot 195/0/0 (194+1 check git; su base originaria
  30692cc era host 1037, boot 183/0/0 = 182+1).

## SWARM2 track D: tool upstream reali musl (integrato su main M17, 2026-12-26)
- GNU make 4.4.1 + GNU tar 1.35 + GNU gzip 1.13 + curl 8.11.1
  (HTTP-only, senza TLS) non modificati, statici musl, sorgenti
  ufficiali pinnate + SHA-256 (`tests/linux-compat/tools/`,
  niente blob nel repo, licenze in docs/THIRD-PARTY.md).
- Prova M6 `/etc/tools-test.sh` exit 54, `COMPAT-TOOLS-OK`:
  make builda un Makefile vero con ricette ash BusyBox
  (up-to-date, rebuild what-if -W, -j2, fail propagation),
  tar+gzip roundtrip byte-exact (`--diff`), curl GET loopback
  HTTP 200 da harness one-shot + https rifiutato.
- Kernel: O_PATH/O_SEARCH implementato (guidato da `tar -C`,
  prima ENOSYS); dup preserva NONBLOCK/PATH.
- Limiti: TLS curl, `tar -I` (richiede /bin/sh POSIX, guest
  nativa), mtime reali (TushiFS senza timestamp), git
  NOT TESTED. Matrice: docs/LINUX_APPLICATION_MATRIX.md.
- Integrazione union: disk.img 16->32 MiB (tools ~2 MiB +
  musl-tls M17 riempivano il default: 37 blocchi liberi,
  M4/M5 self-test falliti, M6 saltato; ora 4101/8126 liberi).
- Baseline union con main M16+audit G+M17: host 1037 PASS,
  boot 182/0/0 (181+1 check tools).

## M17 networking/TLS (integrato su main a3e7440, 2026-12-26)
- TCP/UDP esterni persistenti AF_INET sopra virtio-net
  (connect blocking/nonblock EINPROGRESS, refused/RST/
  timeout, opzioni TTL/MAXSEG/KEEPIDLE/LINGER/PRIORITY,
  broadcast gate), DNS musl getaddrinfo via UDP
  (resolv.conf da lease DHCP): musl-net exit 53.
- TLS 1.3 client Mbed TLS 3.6.2 pinnato (fetch+sha256,
  Apache-2.0, nessun blob nel repo), verifica obbligatoria
  catena+hostname vs CA di test build-time, wrong-host
  rifiutato: musl-tls exit 54.
- Prova vs peer harness socket-netdev (porta host effimera,
  swarm-safe/CI); Internet reale/slirp egress NOT TESTED,
  listen esterno EOPNOTSUPP. Baseline: host 1037 PASS
  (1033+4), boot 181/0/0 (171+10).

## Audit swarm2 G: hardening + docs M13-M20 (2026-12-26)
- Tabella M13-M20 stato/prova/gap (DEVELOPMENT_STATUS.md),
  ROADMAP numerazione coerente M14-M20, claim stale rimossi
  dai 5 doc Linux (MAP_SHARED/SCM, baseline, BusyBox id).
- Fix HIGH/MEDIUM con regressioni: AF_UNIX identity+perms
  (dgram sendto, file sostituito, bind dangling symlink, pin
  target), SCM queue leak, title/comm sanitize,
  copy_file_range regular-only, memfd nome, /proc/self tgid,
  overflow create_buffer trovato dal fuzz.
- Fuzz host ASan 620k -> 920k (+sockaddr/proc-dev/wayland).
  Integrato su main con M16 processi (pgid/jobctl/MAP_SHARED
  file/shm, musl-jobctl exit 54): baseline host 1033 PASS,
  boot 171/0/0 (170+1 M16). Nessuna feature nuova in audit G.

## Wayland (track F, integrato sopra M14+glibc, 2026-12-26)
- Server Wayland subset (wl_display/registry/compositor/shm,
  xdg_wm_base, wl_seat keyboard/pointer evdev) nel desktop
  nativo; client musl-wayland (exit 39) su AF_UNIX generico
  IPC verso listener kernel-owned `/run/user/1000/wayland-0`,
  bridge kernel verso mailbox desktop, memfd_create +
  MAP_SHARED, SCM_RIGHTS di un memfd tradotto in shm id.
- `/run`+`/run/user` aggiunti allo skeleton FHS M14
  (mkimage/installer/seed kernel); `/run/user/1000` 0700
  creato dal kernel al primo connect.
- Baseline union con main (M14+glibc): host 1026 (996+30),
  boot 170 (168+2), 17 suite host. Dettaglio: docs/WAYLAND.md.

## Track C glibc reale (base M13, integrata su main M14, 2026-12-26)
- ld-linux-x86-64.so.2 + libc.so.6 reali (host Ubuntu 24.04,
  glibc 2.39, copie build-time verificate `make glibc-verify`,
  nessun blob nel repo, licenze in docs/THIRD-PARTY.md): app
  nominate glibc-hello/fileio/pthread exit 51-53 (versioning,
  IFUNC, TLS DTV, stdio/fileio, mincore, copy_file_range).
- Stretch: sed/grep di sistema NON modificati exit 0 su
  /etc/motd (+libacl/libselinux/libpcre2 host); statfs/
  sigaltstack ENOSYS con fallback provato.
- Kernel: mmap DENYWRITE/EXECUTABLE/LOCKED, mincore vero,
  copy_file_range vero (EFBIG >1 GiB, overlap overflow-free).
- uname 0.14.0 assertito da glibc-hello e BusyBox. CI installa
  esplicitamente i pacchetti host glibc in tutti i job.
  Baseline integrata: host 996, boot 168 (166+2 check glibc).

## M14 Userspace (2026-12-25)
- FHS completo a build/install/seed: /bin /usr/bin /usr/lib
  /lib /etc (passwd/group/resolv.conf) /tmp sticky 01777
  /var/tmp /home /root, symlink mtab/sh/libc.
- /dev virtuale (null/zero/full/random/urandom/tty, isatty
  vero via TIOCGWINSZ, st_rdev 64-bit) e /proc reale
  (self/cmdline/stat/status, meminfo/cpuinfo/uptime/version/
  mounts; self/exe+fd+maps ENOENT dichiarato).
- Symlink veri TushiFS+VFS: follow component-wise, ELOOP,
  O_NOFOLLOW/lstat/readlink, dangling, exec/PT_INTERP via
  link; perms 12 bit, sticky su unlink/rename, setuid/setgid
  memorizzati mai onorati. Hardlink EPERM onesto.
- App musl-userspace (exit 46, /usr/bin) in self-test M6;
  uname 0.14.0. Baseline integrata: host 996, boot 166.

## Track D IPC/epoll/socket (base M13, 2026-12-25)
- epoll (ET/ONESHOT/MOD/DEL, pwait/pwait2), eventfd, timerfd
  (mono/realtime/boottime, ABSTIME, intervallo), signalfd,
  select/pselect6 veri; poll/ppoll verificati su tutti i tipi.
- AF_UNIX stream+dgram: bind su path VFS (file 0777&~umask,
  permessi connect, unlink+rebind) e abstract, socketpair.
- AF_INET TCP/UDP loopback locale completo (bind/connect/
  listen/accept/send/recv/sendto/recvfrom/sendmsg/recvmsg/
  opzioni/shutdown, nonblocking EAGAIN); UDP esterno via stack
  M9, TCP esterno EHOSTUNREACH dichiarato, slirp NOT TESTED.
- App musl nominate musl-epoll/unix/inet (exit 48/49/50) in
  self-test M6. Limiti dichiarati in LINUX_SYSCALL_STATUS.md.

## M13 Linux Runtime musl (2026-12-25)
- musl reale: 7 app statiche nominate (exit 31-37: hello,
  fileio, stress, time-signal, proc/posix_spawn, pthread,
  syscall) e 4 dinamiche via ld-musl vero (41-44: hello,
  libreria DT_NEEDED/RUNPATH ctor/dtor/TLS, dlopen, TLS
  exe+.so) + static-PIE (45), in self-test M6 con exit code
  assertiti e leak frame esatto.
- PT_INTERP generalizzato via VFS (validazione path/permessi/
  formato, negativi ENOENT/ENOEXEC/EACCES provati), auxv
  completa (AT_SECURE/HWCAP/CLKTCK/FLAGS), log ENOSYS
  rate-limited.
- Kernel: MAP_FIXED/NOREPLACE, CLONE_FILES fd table condivisa,
  clone posix_spawn, madvise MADV_FREE, prlimit set vero
  (EMFILE), sched affinity CPU0, robust list, gettimeofday/
  clock_getres/CPU-time, clock_nanosleep ABSTIME, alarm/
  setitimer, membarrier QUERY=0, rseq/clone3 ENOSYS onesti.
- Toolchain musl-tools (CI + locale), nessun blob musl nel
  repo, licenza MIT in docs/THIRD-PARTY.md. glibc solo audit,
  NOT TESTED. Baseline host 963, boot 162.

## M12 Linux Foundation (2026-12-25)
- Fix CI boot run 51831626310 (156/2, sessione shell): driver
  marker/event-driven, F2/exit reinviati, timeout 180 s, assert
  invariati.
- Linux execve vera (rollback, argv/envp/auxv, PT_INTERP,
  CLOEXEC, handler reset/SIG_IGN, de-exec thread), cwd
  per-processo + dirfd reali, rename/renameat2, truncate/
  ftruncate, fsync/fdatasync, umask+mode, statx, readlink
  EINVAL, link/symlink EPERM, chmod/chown, waitid, prctl,
  arch_prctl GS, getgroups, prlimit64 get, madvise DONTNEED,
  mremap; fix faccessat mode e pwrite offset.
- App nominata linux-m12 (exit 13) in boot test, host test
  path_resolve/rename (+29). Baseline host 886, boot 159.
  musl/glibc NOT TESTED (M13).

## M11 fase 5 compat + chiusura fase 6 (2026-12-25)
- Linux: pipe/pipe2 reali (EOF, EPIPE+SIGPIPE, poll/ppoll),
  segnali veri (rt_sigaction/procmask/return/pending, kill/tgkill,
  handler con ucontext e recovery SIGSEGV, EINTR), fork eager-copy
  dichiarato con fd ereditati e wait4 con stato segnale, clone
  thread con TLS FS + futex wait/wake + clear_tid join,
  getdents64, fstat file/FIFO/console, mprotect incl. PROT_NONE,
  mmap file-backed privata, dup/dup2/dup3/fcntl. App nominata
  linux-posix (67 check, exit 11) in boot test permanente.
- Dynamic ELF: PT_INTERP=/lib/ld-tushi.so.1 (linker nostro:
  DT_NEEDED da /lib, RELATIVE/GLOB_DAT/JUMP_SLOT eager/64/COPY,
  W^X via mprotect) + libtushilinux.so.1 + linux-dynamic
  (exit 12). Interp straniero ENOEXEC; musl/glibc NOT TESTED.
  Socket Linux ed execve: ENOSYS onesto provato.
- Windows: registry moduli per-processo, import DLL ricorsivi da
  /lib, DllMain chiamato (attach/detach), TLS directory PE con
  template+callback per-thread, LoadLibrary/FreeLibrary refcount
  con unmap, GetModuleHandle/GetProcAddress, TlsAlloc API,
  CreateThread/WaitForSingleObject/GetExitCodeThread. App
  win-posix (exit 21) con testdll.dll runtime. SEH non
  implementato, dichiarato.
- user32.dll nostra: RegisterClass/CreateWindowEx/ShowWindow/
  GetMessage/DispatchMessage/DefWindowProc, WM_CREATE/PAINT/
  CLOSE/DESTROY/QUIT, BeginPaint/FillRect/TextOutA; finestra vera
  nel compositor Tushi (una per processo). App win-gui (exit 22)
  lanciata da shell nel boot test: WINDOW-OPEN -> WINDOW-CLOSED.
- Fase 6: docs/SDK.md (build app console/GUI, gfx, gui_client,
  esempi veri, limiti, performance compositor misurata QEMU/TCG),
  desktop reliability riverificata (crash client WINDOW-DEAD +
  BYE pulito WINDOW-CLOSED, drain mailbox prima del reap).
- ADR-013. Baseline: host 841 PASS, boot 156/0/0 (vedi TESTING.md).

## M11 fase 4 hardware + parte fase 6 (2026-12-25)
- APIC reale da MADT (ADR-012): LAPIC+IOAPIC, override IRQ,
  timer LAPIC calibrato contro PIT, IRQ legacy su vettori 32-47
  via IOAPIC, fallback PIC+PIT dichiarato e forzabile (\NOAPIC),
  x2APIC in fallback. Marker APIC-OK / APIC-FALLBACK.
- SMP: AP via INIT/SIPI (trampolino real-mode temporaneo),
  GDT/TSS/timer per-CPU, IPI ping, work-queue, TLB shootdown su
  kernel_unmap. SMP-OK cpus=4 in QEMU -smp 4 (contatori che
  avanzano, IPI risposte, job completati); scheduler/processi
  restano sul BSP, limite dichiarato. -smp 1 resta verde.
- GOP multi-risoluzione: \video.cfg (SetMode esatto o
  GOP-MODE-UNAVAILABLE senza schermo nero), desktop provato a
  1024x768, 1280x800, 1920x1080 con screendump dimensioni+pixel e
  click dock a coordinate scalate; frame cost compositor misurato
  in QEMU/TCG (GFX-OK frame_ticks_x10, vedi TESTING.md).
- Hardware report: syscall hwinfo + comando shell `hwinfo`
  (CPU vendor/model/core, RAM, ACPI, PCI con driver associato),
  marker HWREPORT-OK al boot e da shell.
- NVMe polling completo: admin+IO queue, identify controller/
  namespace, read/write/flush chunk 8 KiB PRP1+PRP2, TushiFS su
  finestra sicura, persistenza due-boot (NVME-OK,
  NVME-TUSHIFS-OK, NVME-PERSIST-OK), registry VFS, mai
  auto-format. Namespace 1 e LBA 512 soltanto. xHCI resta
  PIANIFICATO (una sola aggiunta storage per fase).
- Desktop reliability: /bin/crashclient crasha in finestra; il
  desktop lo reapa (WINDOW-DEAD) e resta vivo (F2 tema dopo il
  crash), test permanente.
- docs/REAL-HARDWARE-PLAN.md: primo boot live USB su ASUS/Acer,
  Secure Boot off poi on/MOK, foto/log, recovery, criteri
  pass/fail, HCL. Hardware reale NOT TESTED.

## M11 fase 3 — Sicurezza (2026-12-25)
- Multiuser vero (ADR-010): uid/gid per processo, sessione
  desktop/shell/app uid/gid 1000, desktop sola CAP_DISPLAY, root
  solo `serviced` dichiarato (broker installer/updater via
  `admin ...`). Spawn eredita senza capability, SPAWN_EX solo da
  root, setuid/setgid root-only con drop irreversibile, syscall
  privilegiate (raw disk/FB/input/ping) per uid 0 o capability:
  FB claim non piu' per nome processo. Permessi owner/group/other
  enforced (owner_gid inode), /home di uid 1000, desktop.conf in
  /home. Regressione permtest SECURITY-USER-OK.
- Self-test gating (F4): M3-M6/M9 distruttivi solo dietro gate
  live/test (`\SELFTEST` ESP o `/etc/selftest`); installato
  SELFTEST-SKIP; installer non copia bad-elf/win-bad/shell-script.
- Ed25519 update/kernel (ADR-011): SHA-512 + verifica Ed25519
  RFC 8032 scritti da noi, pacchetto v2 firmato (chiave TEST
  dichiarata tushi-test-key-1), HMAC v1 rifiutato, nessuna chiave
  privata/simmetrica sul device; bootloader verifica firma
  detached di ogni slot kernel.
- Trial boot: TRIAL.CFG su ESP, contatore persistito prima del
  jump, conferma solo a desktop su (BOOT-CONFIRMED, slot+versione
  committati solo allora), rollback automatico dopo 3 tentativi.
- Secure Boot provato in OVMF con chiavi TEST snakeoil
  (scripts/secure-boot-test.sh): firmato boota, non firmato
  Access Denied. Produzione/hardware reale NOT TESTED.
- Host test security (cred/SHA-512/RFC 8032/pacchetto) e boot
  test sicurezza/trial/Secure Boot permanenti; conteggi in
  TESTING.md. Limiti residui in SECURITY.md (login, SMAP/SMEP,
  KASLR/ASLR, provisioning chiavi produzione).

## M10 — Release engineering (2026-12-25)
- Immagine GPT con ESP FAT32 (scripts/make-gpt.py), boot verificato
  dall'immagine prodotta; VFS multi-disco con root TushiFS in
  partizione GPT (GUID custom) o whole-disk legacy.
- Installer ring-3 (/bin/installer <disk> --yes <user>): GPT
  ESP+TushiFS, copia sistema, utente/home/config; rifiuta senza
  --yes e il disco root montato; reboot dal disco installato senza
  live con desktop (screenshot docs/m10-desktop.png).
- Bootloader slot A/B (kernel.elf/kernelb.elf + tushi.cfg) con
  recovery automatica all'altro slot (RECOVERY-OK).
- Updater (/bin/updater apply|rollback|status): pacchetto TUPD
  verificato SHA-256+HMAC prima di scrivere (HMAC non e' firma
  asimmetrica; chiave fixture pubblicata), allowlist target,
  version policy monotona, update corrotto rifiutato, rollback
  provato. Syscall DISK_INFO/READ/WRITE root-only.
- Release candidate locale 0.1.0-rc1: make release -> build/release/
  con SHA256SUMS e note oneste. Nessuna pubblicazione.

## M9 — Hardware e networking (2026-12-25)
- AHCI SATA polling DMA multi-device (IDENTIFY, read/write,
  TushiFS su finestra offset, persistenza due boot; self-test solo
  su disco scratch sicuro, mai sul disco ESP/root). NVMe PIANIFICATO.
- USB UHCI + HID boot kbd/mouse, eventi nello stesso input subsystem
  PS/2, provati con input iniettato QEMU. xHCI PIANIFICATO.
- AC97 PCM out, tono 440 Hz verificato da WAV capture analizzata.
- virtio-net legacy + stack IPv4 nostro (Ethernet/ARP/ICMP/UDP/
  DHCP/DNS/TCP client), syscall NET_INFO/NET_PING, app netinfo.
  Prova contro peer Python su socket netdev: egress UDP host
  bloccato dalla sandbox rende il DNS proxy slirp irraggiungibile
  (pcap-verificato), dichiarato in docs/HARDWARE.md.
- ACPI base (RSDP/XSDT/MADT/HPET/MCFG/FADT, CPU count), HCL onesta
  solo-QEMU in docs/HARDWARE.md. Screenshot docs/m9-desktop.png.

## M8 — Applicazioni native (2026-12-25)
- Explorer, Terminal, Text, Calculator, Task Manager, Settings:
  app ring 3 vere su SDK+WM, lanciate dal dock con input PS/2
  iniettato nei test; dati reali (TushiFS, proc_list, sysinfo).
- Persistenza verificata al reboot: tema light da
  /etc/desktop.conf e testo salvato da Text riletto.
- Screenshot docs/m8-desktop.png; Store/Browser/Media PIANIFICATO.

## M7 — Grafica e desktop (2026-12-25)
- Driver PS/2 tastiera+mouse (IRQ1/IRQ12), display/shm kernel con
  FB claim esclusivo e input solo per il display server.
- Compositor/WM ring 3 con surface shm per client, dirty-rect
  present, drag/resize/snap/minimizza/massimizza/Alt+Tab, F2 tema.
- Tushi Desktop: wallpaper firma, top bar con orologio RTC, dock
  flottante glass, toast, light/dark persistito. Frame full-screen
  misurato ~1 tick (10 ms) in QEMU, nessun claim 60 fps.
- Host test grafica/scancode 52; screenshot docs/m7-desktop.png.

## M6 — Prime app Linux e Windows (2026-12-25)
- Layer syscall Linux x86-64 nel dispatcher: linux_hello statico
  nostdlib da TushiFS stampa, legge /etc/motd, crea/scrive/rilegge
  file, brk/mmap/munmap, clock/uname/getpid/getrandom, syscall
  sconosciuta = ENOSYS controllato, exit 7.
- PE32+ win_hello con kernel32.dll nostra clean-room: import
  resolution + IAT, relocazioni DIR64 (run a base forzata),
  PEB/TEB via GS, heap/VirtualAlloc/CreateFileA/ReadFile, exit 9.
  PE con DLL assente rifiutato pulito.
- Tabelle docs/COMPAT-LINUX.md / COMPAT-WINDOWS.md verificate dai
  test; screenshot docs/m6-boot.png.

## M5 — Userspace e fondamenta compat (2026-12-25)
- Exec da TushiFS con personality nativa/Linux/Windows (ADR-008),
  argv/envp/auxv, spawn/wait exit code, mmap/munmap anonima,
  stdin seriale bloccante, permessi enforced, SDK nativa,
  shell ring 3 interattiva respawnata da init, mkimage host.
- Parser ELF64/PE32+ puri con host test ostili (48 + 57).
  Screenshot docs/m5-boot.png.

## M4 — Storage e filesystem (2026-12-25)
- PCI scan legacy + BAR decode, VirtIO block transitional con
  virtqueue split, polling, bounce DMA, flush; PMM contiguous.
- TushiFS v1: superblock/bitmap/inode con CRC32, file fino a
  ~4 MiB con blocco indiretto, directory, truncate/unlink/list,
  mount che rifiuta corruzione (fsck-lite bitmap/blocchi condivisi),
  auto-format solo su disco interamente zero.
- VFS root mount + fd per-processo: open/read/write/close/seek/
  stat/listdir da ring 3 via syscall.
- Test: host pci 35 + tushifs 115, boot disco due passaggi con
  persistenza byte-exact 200 KiB, immagine corrotta rifiutata con
  kernel vivo. Screenshot docs/m4-boot.png.

## M3 — Multitasking (2026-12-25)
- Scheduler preemptive PIT 100 Hz, thread kernel, idle, sleep,
  priorita'; spinlock IRQ-safe attorno a heap/PMM/VMM, mutex e
  semaforo bloccanti.
- Processi ring 3: PML4 per processo (meta' kernel condivisa),
  loader ELF64 embedded con W^X, stack utente con guard page,
  fault utente che termina solo il processo.
- Syscall native SYSCALL/SYSRET (ADR-007): write/exit/getpid/
  yield/sleep/ipc, copy_from/to_user validata, argomenti ostili
  respinti con errori. IPC mailbox 8x64B bloccante.
- Test: marker SCHED/MUTEX/SEM/USER/EXIT/SYSCALL/IPC/ISOLATION,
  ping-pong IPC 100 round trip da ring 3, isolamento same-VA,
  4 fault utente, accounting frame esatto. Screenshot
  docs/m3-boot.png.

## M2 — Kernel foundation (2026-12-25)
- Kernel higher-half a 0xFFFFFFFF80000000 (mcmodel=kernel) caricato
  fisicamente a 1 MiB, trampoline entry, page table proprie: direct
  map RAM, framebuffer con PAT write-combining, heap 1 MiB, stack con
  guard page, W^X per segmento con EFER.NXE e CR0.WP (ADR-006).
- GDT/TSS/IST1, IDT ed eccezioni 0-31 con dump registri, PMM bitmap,
  VMM 4 livelli, heap kmalloc/kfree con coalescing, PIC 8259
  rimappato, PIT 100 Hz, logging strutturato, HAL arch/x86_64,
  driver seriale COM1.
- Test: host 77/0/0, boot QEMU 38/0/0 incl. 6 fault indotti
  (unmapped/RO/NX/div0/guard), RAM 128/256/512 MiB, negativi M1
  invariati. Screenshot docs/m2-boot.png.
- APIC/SMP e user space restano fuori da M2 (docs/MEMORY.md,
  docs/INTERRUPTS.md).

## M1 — Primo boot (2026-12-25)
- Bootloader UEFI x86-64 proprio (BOOTX64.EFI): Simple File System,
  loader ELF64 con validazione, GOP, RSDP ACPI, memory map,
  ExitBootServices con retry, boot-info versionata, error path
  controllato con marker seriali.
- Kernel freestanding: entry asm, COM1, validazione boot-info,
  accounting RAM, identity screen su framebuffer, panic handler.
- ESP FAT via mtools; boot test QEMU con marker, screendump e
  test negativi; unit test host.

## M0 — Fondazione (2026-12-25)
- Struttura repo, docs (architettura, roadmap, building, testing,
  security, contributing), ADR-001..005, Makefile, script QEMU, CI.
