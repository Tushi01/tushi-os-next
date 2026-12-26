# Linux application matrix

Solo app nominate effettivamente eseguite in QEMU (self-test M6,
exit code assertiti, leak frame esatto). Nessuna claim generica
"compatibile Linux". Toolchain musl: musl-gcc (musl-tools
1.2.4, Ubuntu 24.04), sorgenti in `tests/compat/linux/musl/`,
build da Makefile. glibc: app nominate track C sotto
(gcc+glibc host Ubuntu 24.04/2.39, ld-linux reale).

## App nostdlib (M6-M12)

| App | Tipo | Prova | Exit |
|---|---|---|---|
| linux-hello (`/bin/linux-hello`) | ELF64 statico nostdlib, syscall grezze | LINUX-HELLO/AUXV/FILE/BRK/MMAPP/ENOSYS/APP-OK | 7 |
| linux-posix (`/bin/linux-posix`) | ELF64 statico nostdlib | SIGNAL/PIPE/SIGPIPE/FORK/SIGSEGV/EINTR/CLONE-FUTEX/DIRENT-MPROTECT/POSIX-APP-OK | 11 |
| linux-dynamic (`/bin/linux-dynamic`) | ET_DYN PT_INTERP=/lib/ld-tushi.so.1, DT_NEEDED libtushilinux.so.1 (nostra) | LD-TUSHI-OK, LINUX-DYNAMIC-OK | 12 |
| linux-m12 (`/bin/linux-m12`) | ELF64 statico nostdlib, M12 | M12-*/APP-OK, check numerati | 13 |

## App musl statiche (M13, musl-gcc -static)

| App | Superficie esercitata | Marker | Exit |
|---|---|---|---|
| musl-hello | printf/puts/snprintf, getenv, getauxval (PAGESZ/SECURE), getuid, dlopen statico rifiutato onesto | MUSL-HELLO-OK | 31 |
| musl-fileio | mkdir/fopen/fprintf/fgets/fseek/fstat/stat/access/opendir/readdir/rename/chdir/getcwd/fread/unlink/rmdir, ENOENT | MUSL-FILEIO-OK | 32 |
| musl-stress | malloc/calloc/realloc/free (128 alloc pattern-verificate, 1-2 MiB), qsort, snprintf/sscanf %f | MUSL-STRESS-OK | 33 |
| musl-time-signal | clock_gettime mono/realtime, gettimeofday, clock_getres, nanosleep, clock_nanosleep ABSTIME, sigaction+raise, sigprocmask/sigpending, setitimer SIGALRM | MUSL-TIME-SIGNAL-OK | 34 |
| musl-proc | fork+waitpid, fork+execve musl-hello, pipe+dup2, posix_spawn, execve ENOENT | MUSL-PROC-OK | 35 |
| musl-pthread | 4 thread mutex contatore esatto 40000, condvar, __thread, join, fd aperto in thread letto da main (CLONE_FILES) | MUSL-PTHREAD-OK | 36 |
| musl-syscall | sched_getaffinity CPU0, membarrier QUERY/EINVAL, rseq/clone3 ENOSYS, robust list set/get+EINVAL, MAP_FIXED/NOREPLACE EEXIST, MAP_SHARED|ANON ENOSYS (file vero da M16, musl-jobctl), MADV_FREE, prlimit NOFILE+EMFILE+EINVAL/EPERM, getcpu | MUSL-SYSCALL-OK | 37 |
| musl-epoll | eventfd (counter/semaphore/EAGAIN/EINVAL), timerfd mono+realtime ABSTIME+intervallo, signalfd, epoll ADD/MOD/DEL/ET/ONESHOT su pipe/socketpair/eventfd/timerfd/signalfd, target chiuso, select/pselect/poll/ppoll, negativi fd ostili | MUSL-EPOLL-OK | 48 |
| musl-unix | AF_UNIX stream bind VFS/listen/connect/accept/echo fork/shutdown/EPIPE, EADDRINUSE/ENOENT/ECONNREFUSED/EACCES chmod000, unlink+rebind, abstract, dgram sendto/recvfrom+reply/connected/MSG_TRUNC/EMSGSIZE, poll | MUSL-UNIX-OK | 49 |
| musl-inet | AF_INET TCP loopback bind effimera/connect/accept/fork/shutdown, EADDRINUSE/EACCES porta privilegiata/EADDRNOTAVAIL/ECONNREFUSED locale+esterno onesto, opzioni+NODELAY+RCVTIMEO, UDP loopback connected/ECONNREFUSED, sendmsg iov | MUSL-INET-OK | 50 |
| musl-net (M17, via shell nel boot peer) | esterno vero su virtio-net vs peer harness 10.0.2.2/10.0.2.3: getaddrinfo musl via UDP DNS (peer.test + NXDOMAIN), TCP echo 30 KiB/PEEK/WAITALL/shutdown-EOF, source 64 KiB+FIN, connect nonblock EINPROGRESS/poll/SO_ERROR, refused blocking+nonblock, RST mid-connection ECONNRESET, RCVTIMEO, UDP echo unconnected/connected/1400B, ICMP ECONNREFUSED, broadcast gate SO_BROADCAST, opzioni TTL/MAXSEG/KEEPIDLE/LINGER/PRIORITY, fork esterno | MUSL-NET-OK (+DNS/TCP/SOURCE/CONNECT/UDP) | 53 |
| musl-tls (M17, via shell nel boot peer) | TLS client Mbed TLS 3.6.2 pinnato musl-statico, verifica obbligatoria catena+hostname vs CA di test build-time, sessione peer.test ping/pong, cert wrong-host other.test rifiutato | MUSL-TLS-OK + MUSL-TLS-BADCERT-REJECTED | 54 |
| musl-userspace (`/usr/bin/musl-userspace`, M14) | FHS/passwd/group/resolv, /dev zero/null/full/random/urandom/tty (semantica+errno), /proc self/cmdline/stat/status/meminfo/cpuinfo/uptime/version/mounts+ls d_type, symlink follow/lstat/readlink/NOFOLLOW/ELOOP/dangling/dir/exec, sticky /tmp, cwd/dirfd virtuali | MUSL-USERSPACE-OK (+TTY/CHILD) | 46 |
| musl-jobctl (M16) | getpgrp/getpgid/getsid/setsid/setpgid regole+negativi, SIGSTOP/SIGTSTP stop vero WUNTRACED una volta, SIGCONT WCONTINUED+handler, TSTP handler/ignore/blocked-pending, kill -pgid e SIGKILL su fermato, waitpid(0), setpgid figlio exec EACCES, setsid figlio, waitid P_PGID CLD_STOPPED/CONTINUED/KILLED, tcgetpgrp/tcsetpgrp+SIGTTIN stop/EIO bloccato+SIGTTOU bloccato, shm_open/ftruncate/mmap MAP_SHARED+mutex PTHREAD_PROCESS_SHARED+futex shared wake/wait+fork-inherit+msync/pread+shm_unlink/ENOENT/EINVAL, MAP_SHARED file+exit writeback+EACCES readonly+anon ENOSYS+msync ENOMEM | MUSL-JOBCTL-OK | 54 |
| musl-wayland-real (WAYLAND2, via shell) | libwayland-client 1.22.0 + xdg-shell (wayland-protocols 1.32) + libffi 3.4.4 vendored, musl statico: registry 7 globals, wl_output v4 1280x800, seat v7 keymap xkb mmap, shm pool/buffer multi-fd SCM_RIGHTS, subsurface gialla, clipboard self round-trip via pipe fd, maximize 1264x620 + restore 480x320, input evdev key 30; screendump checker+subsurface assertito | LIBWAYLAND-DONE | 41 |
| musl-timestamps | timestamp TushiFS veri: utimensat/futimens/AT_EMPTY_PATH/utimes/utime set/get esatti, UTIME_NOW/OMIT, symlink NOFOLLOW vs follow, permessi Linux (esplicito owner-only EPERM, now write-o-owner EACCES su file root 0644/0666), stat/statx a/m/c (btime fuori mask), relatime, mtime genitore, rename ctime, truncate same-size, realtime monotono | MUSL-TIMESTAMPS-OK | 55 |
| musl-review | regressioni review M13: churn fd 4 thread (slot unici, contenuto esatto) + fork durante churn + leak round tabella piena x2, dup refcount, O_NOCTTY, NOFILE dup2/dup3 EBADF + F_DUPFD EINVAL, AS mremap/brk, MAP_FIXED alto + plain mmap, readv/writev esatti, getcpu tcache EINVAL, affinity mask/size EINVAL, clock COARSE/BOOTTIME, getitimer/alarm valori veri + tv negativo EINVAL, nanosleep overflow EINTR, itimer fork disarmato + alarm/robust non sopravvivono execve, get_robust_list altro task, clone SETTID bad ptr EFAULT senza figlio | MUSL-REVIEW-OK (+MUSL-REVIEW-EXEC-OK) | 38 |

## App musl dinamiche (M13, ld-musl reale in /lib)

| App | Tipo/librerie | Prova | Exit |
|---|---|---|---|
| musl-dyn-hello | PIE, PT_INTERP /lib/ld-musl-x86_64.so.1, DT_NEEDED libc.so | MUSL-DYN-HELLO-OK | 41 |
| musl-dyn-lib | + DT_NEEDED libmusltest.so (RUNPATH /lib), ctor/dtor exe+.so, dato/funzione via PLT/GOT, __thread in .so | MUSL-LIB-CTOR/EXE-CTOR/DYN-LIB/LIB-DTOR-OK | 42 |
| musl-dlopen | dlopen/dlsym/dlclose /lib/libmusltest.so, dlopen mancante NULL+dlerror | MUSL-DLOPEN-OK | 43 |
| musl-dyn-tls | __thread in exe e .so, main+thread valori distinti | MUSL-DYN-TLS-OK | 44 |
| musl-static-pie | musl -static-pie, PT_DYNAMIC senza interp, self-reloc | MUSL-STATIC-PIE-OK | 45 |
| musl-dyn-loadmin | PT_INTERP /lib/interp-loadmin.so.1 (fixture nostdlib, PT_LOAD da vaddr 0x20000): AT_BASE == load bias 0x30000000 | INTERP-LOADMIN-OK | 47 |

## Negativi PT_INTERP (M13, spawn deve fallire)

| Fixture | PT_INTERP | Errno atteso |
|---|---|---|
| musl-badinterp-foreign | /lib/ld-linux-x86-64.so.2 (assente) | ENOENT |
| musl-badinterp-malformed | /bin/bad-elf (troncato) | ENOEXEC |
| musl-badinterp-nonexec | /etc/motd (0644) | EACCES |
| musl-badinterp-relative | lib/ld.so | ENOEXEC |
| musl-badinterp-etexec | /bin/musl-hello (ET_EXEC) | ENOEXEC |
| musl-badinterp-selfinterp | /bin/musl-dyn-hello (ha PT_INTERP) | ENOEXEC |

## App terze grandi musl statiche (swarm track E)

Sorgenti ufficiali pinnate + checksum, fetch riproducibile
`tests/linux-compat/apps/fetch.sh` in `build/apps-src/`
(niente sorgenti committati; download bloccato = build
fallisce rumorosamente, cache verificata = niente rete;
fallback dichiarato non automatico: `apt-get source` con
re-pin). Toolchain: musl-gcc (musl-tools 1.2.4) `-O2 -s
-static`. Licenze/provenienza: THIRD-PARTY.md.

| App | Versione/licenza | Prova | Exit |
|---|---|---|---|
| lua (`/bin/lua`, 350128 B) | Lua 5.4.8, MIT, `-DLUA_USE_POSIX` (no readline, no dlopen) | interprete vero esegue `/usr/share/lua/selftest.lua`: string (format/match/gsub/rep), table sort/concat/pack, math/libm, closure/metatable/coroutine/pcall, utf8, io su TushiFS (write/seek/read/lines/remove), os getenv/time/date/clock; LUA-APP-OK | 51 |
| sqlite3 CLI (`/bin/sqlite3`, 1419024 B) | SQLite 3.50.4, public domain, amalgamation + shell.c, THREADSAFE=1, OMIT_LOAD_EXTENSION, ENABLE_MATH_FUNCTIONS | `--version` stampa 3.50.4 (CLI interattiva/SQL da stdin NOT TESTED: spawn kernel passa un solo arg) | 0 |
| sqlite-test (`/bin/sqlite-test`, 1083184 B) | SQLite 3.50.4 amalgamation + harness nostro | DB su TushiFS `$HOME/sqlite-selftest.db`: CREATE/INSERT 100 righe in transazione/bind, SELECT aggregati esatti, integrity_check=ok, lock esclusivo vs contender forkato = SQLITE_BUSY (fcntl F_SETLK veri), close/reopen; boot successivi stesso disco: SQLITE-PERSIST-OK (conteggi verificati, boot incrementato); SQLITE-APP-OK | 52 |

Fix syscall guidato: fcntl F_GETLK/F_SETLK/F_SETLKW erano
ENOSYS e SQLite non apriva nessun DB; ora lock POSIX
byte-range veri in `kernel/syscall.c` (semplificazioni
dichiarate: reap lazy a owner morto invece di release a
close, niente split di range, niente deadlock detection,
alias su inode riusato). Limitazioni app: Lua
`package.loadlib`/C modules assenti (no dlopen statico),
`os.execute`/`io.popen` NOT TESTED (shell nativa non
POSIX); SQLite WAL NOT TESTED (richiede mmap SHARED/shm,
journal DELETE+synchronous FULL provati), estensioni
loadable omesse a compile-time. Python: vedi sezione
CPython sotto (SWARM2 track C).

## BusyBox reale (upstream, statico musl)

BusyBox **1.37.0** ufficiale
(`https://busybox.net/downloads/busybox-1.37.0.tar.bz2`,
SHA-256 `3311dff3…043a4` pinnato e verificato a ogni build,
GPL-2.0-only: `docs/THIRD-PARTY.md`), build statico con
musl-gcc (musl-tools 1.2.4) da
`tests/linux-compat/busybox/build-busybox.sh` +
`busybox.config.fragment` (allnoconfig + ash e gli applet
sotto; niente rete/init/suid, niente prefer-applets/standalone:
ogni applet e' un execve reale di `/bin/busybox`). Nessun
sorgente/binario BusyBox nel repo: fetch+checksum in
`build/busybox-cache/` (`BUSYBOX_TARBALL=` per cache offline,
checksum sempre imposto). Prova: self-test M6, uid/gid 1000,
dispatch argv[0] (`echo BUSYBOX-ARGV0-OK`, exit 0) e
`busybox sh /etc/busybox-test.sh` su file veri in
`/home/bbtest`, output ed exit assertiti per applet in-script,
exit **48**, marker `COMPAT-BUSYBOX-OK`, cleanup completo
(leak frame esatto a fine M6). Nessun ENOSYS da BusyBox nel
log seriale.

| Applet | Prova | Esito |
|---|---|---|
| sh (ash) | `sh -c` aritmetica `$((6*7))`, pipe in `sh -c`, command substitution, redirect, builtin echo/printf/test | PASS |
| echo, printf | output esatto, formati `%d`/`%s` | PASS |
| mkdir, pwd, cd | crea dir+subdir, pwd esatta | PASS |
| cat, head, tail, wc | file 3 righe, head -n2, tail -n1, wc -l=3 | PASS |
| grep | match esatto, `-q` no-match exit 1 | PASS |
| sed | `s/beta/BETA/` esatta | PASS |
| cp, mv | contenuto copiato, rename + sorgente sparita | PASS |
| ls | nomi presenti, `ls -l` su file | PASS |
| test, true, false | `-f`/`-d`/`-e`, numerico, stringa, exit 0/1 | PASS |
| env | `env BBVAR=xyz42 sh -c 'echo $BBVAR'` | PASS |
| id | `id -u`=1000, `id` uid=1000 | PASS |
| uname | `-s`=TushiOS, `-m`=x86_64, `-r`=0.14.0 | PASS |
| date | `+%Y-%m-%d` forma ISO (RTC reale), `+%s` > 1e9 | PASS |
| tr, rm, rm -rf | pipe `tr a-z A-Z`, rimozione file e albero | PASS |
| touch, sleep | `touch` crea file, `touch -t 200001010000.00` tempo esatto (`test -ot`), `touch` now (`-nt`), `touch -r` copia tempi riferimento (ne' -nt ne' -ot), `sleep 0.05` frazionario; timestamp TushiFS veri via utimensat | PASS |

Fix kernel guidato da BusyBox: gli fd si chiudono all'exit,
non al reap (`process_close_fds_on_exit`: syscall exit/
exit_group/native + idle per zombie da segnale/fault, solo
ultimo thread). Prima, la command substitution ash deadlockava:
il padre legge la pipe fino a EOF prima di wait4, lo zombie
teneva aperto il write-end fino al reap. Secondo fix da
churn fork/exec: `proc_start` cattura pid/log prima di
`task_start` (il figlio poteva uscire ed essere reapato prima
del ritorno, `p->task` NULL, panic). Limite residuo
dichiarato: exit_group con thread fratelli vivi chiude gli fd
all'ultimo reap, non subito. L'installer copia BusyBox
nel sistema installato con i link applet in `/bin`
(SWARM3 track D, vedi sotto "Sistema installato"). Applet
non in config (rete, init, mount, vi, tar BusyBox) =
NOT TESTED, nessuna claim; touch in config e provato
dal track timestamps.

Limitazioni per app: vedi limiti dichiarati in
LINUX_RUNTIME.md (MAP_SHARED file/memfd limiti M16/M20, robust owner-death,
/proc senza self/exe+fd+maps, tty senza termios, TCP/UDP esterni
provati vs peer harness M17; Internet reale/slirp egress NOT TESTED).
Regressioni audit swarm2 G nelle app esistenti: musl-unix stage G
check 62-81 (dgram perm, bind dangling symlink, file socket
sostituito, connect via symlink), musl-wayland SCM queue leak +
memfd nome NULL, musl-userspace /proc/self tgid da thread non-leader.

## Tool upstream reali (SWARM2 track D + SWARM3 track F, statici musl)

GNU make/tar/gzip + curl non modificati, sorgenti ufficiali
pinnate + SHA-256 verificato a ogni build da
`tests/linux-compat/tools/build-tools.sh` in `build/tools-cache/`
(niente sorgenti/binari committati; download bloccato = build
fallisce rumorosamente, `TOOLS_TARBALL_DIR=` per cache offline
con checksum sempre imposto). Toolchain musl-gcc
`-O2 -static -s`, NLS/guile/loadable-module disattivati per
make. Licenze/provenienza: THIRD-PARTY.md. Prova: self-test
M6, `busybox sh /etc/tools-test.sh` (uid/gid 1000) su file veri
in `/home/tooltest`, output ed exit assertiti in-script, exit
**54**, marker `COMPAT-TOOLS-OK`, cleanup completo.

| App | Versione/licenza | Prova | Exit script |
|---|---|---|---|
| make (`/bin/make`, 315024 B) | GNU Make 4.4.1, GPL-3.0-or-later | `--version` esatta; Makefile vero (variabili, `$(wildcard)`/`$(sort)`, pattern rule `%.o: %.c`, automatic vars `$@`/`$<`, `.PHONY`) con ricette eseguite da BusyBox ash (`SHELL=/bin/busybox`, `.SHELLFLAGS=sh -c`): build completa, output esatto, secondo run up-to-date senza rieseguire ricette, rebuild da mtime reale: `sleep 0.05` + BusyBox `touch hello.c` (utimensat su timestamp TushiFS veri) ricostruisce solo `hello.o`+`app.txt` (`main.o` no), run successivo up-to-date, build parallelo `-j2` (jobserver), ricetta fallita propagata come exit != 0 | 54 |
| tar (`/bin/tar`, 771664 B) | GNU tar 1.35, GPL-3.0-or-later | `--version`; crea archivio di albero con file binario (`--sort=name`), listing esatto, estrae in dir fresca (`-C out`, niente `-m`: restore mtime archiviato via utimensat, assertito `test -ot arc.tar`), `--diff` byte-exact contro l'archivio originale, contenuti/dimensioni assertiti | 54 |
| gzip (`/bin/gzip`, 142256 B) | GNU gzip 1.13, GPL-3.0-or-later | `--version`; `gzip -n -c` + `-t` + `-dc` roundtrip byte-exact (dimensione identica), pipe `gzip -dc \| tar -tf -`, archivio compresso via pipe `tar -cf - \| gzip` (verificato `gzip -t`), estrazione via pipe `gzip -dc \| tar -xf -`, input corrotto rifiutato da `-t` | 54 |
| curl (`/bin/curl`, 1511792 B) | curl 8.11.1, licenza curl (MIT/X-derivate), **TLS mbedTLS 3.6.2** (pin M17, `--with-mbedtls`; niente zlib/brotli/zstd/psl/idn2/nghttp2, IPv6 off, HTTP/1.1), CA bundle Mozilla `cacert-2026-12-03.pem` pinnato+SHA-256 in `/etc/ssl/certs/ca-certificates.crt`, default compilato `--with-ca-bundle` | `--version` (mbedTLS/3.6.2, Protocols: http https); GET `http://127.0.0.1:18080/tools-proof` dal server one-shot nostro `/bin/tools-httpd`: HTTP 200, body esatto, server exit 0 (M6); **HTTPS verificato** vs peer harness locale M17 (`/etc/curl-https-test.sh`, exit 55): GET `https://peer.test:18086` con `--cacert` CA di test build-time: 200 + body esatto, verifica catena+hostname; wrong-host (cert other.test, :18087) rifiutato exit 60; cert CA non fidata (rogue CA, :18088) rifiutato exit 60; bundle Mozilla default rifiuta la CA di test exit 60 (test CA non in default trust). Verifica mai disattivata (niente `-k`) | 54 + 55 |

Fix syscall guidato: `O_PATH`/`O_SEARCH` era ENOSYS e
`tar -C` falliva (`Cannot open: Function not implemented`);
ora fd O_PATH veri (`FD_FLAG_PATH`: fchdir/openat/fstat ok,
read/write/seek/getdents EBADF, F_GETFL lo riporta, dup lo
preserva; semplificazione dichiarata: l'open sottostante
applica ancora i permessi di lettura). Anche dup ora
preserva NONBLOCK/PATH (status flag condivisi).

Limiti dichiarati: curl HTTPS provato **solo vs peer TLS
locale harness** (CA di test via `--cacert` esplicito);
**Internet reale/slirp egress NOT TESTED**, nessun claim di
raggiungibilita' pubblica; bundle Mozilla provato come
default caricato (rifiuta CA di test), non contro un server
pubblico; redirect/auth/cookie/proxy/HTTP2/compressione curl
NOT TESTED; CA di test (solo cert pubblico) in immagine a
`/etc/ssl/certs/tushi-test-ca.crt` per l'harness, fuori dal
bundle default; DNS esterno oltre peer.test, HTTP
esterno/slirp NOT TESTED; make senza guile/loadable module (dlopen statico),
jobserver provato solo `-j2` su 2 oggetti; tar senza
ACL/xattr/sparse/remote (rsh); gzip
solo formato gzip (niente unzip/zcat alias); `tar -I
/bin/gzip` NON funziona in-guest: GNU tar esegue il programma
di compressione via `/bin/sh -c` hardcoded (src/system.c) e
`/bin/sh` guest e' la shell nativa Tushi, non POSIX, quindi
-I produce un archivio non compresso (verificato: figlio
execve sh nativa exit 0, `gzip -t` rifiuta). La prova usa
pipe esplicite tar|gzip; -I resta NOT TESTED finche' /bin/sh
non sara' POSIX (BusyBox ash).

## git reale (SWARM3 track B, statico musl)

git **2.47.1** ufficiale
(`https://mirrors.edge.kernel.org/pub/software/scm/git/git-2.47.1.tar.xz`,
SHA-256 `f3d8f9bb…ed310` cross-checkato contro
`sha256sums.asc` ufficiale kernel.org, GPL-2.0-only:
`docs/THIRD-PARTY.md`) + zlib **1.3.1** ufficiale
(github.com/madler/zlib release, SHA-256 `9a93b2b7…df23`,
licenza zlib), build statico musl-gcc da
`tests/linux-compat/git/build-git.sh` in `build/git-cache/`
(niente sorgenti/binari committati; `GIT_TARBALL_DIR=` per
cache offline, checksum sempre imposto). Configurazione
minima dichiarata: singolo binario `/bin/git` (3956824 B,
sottocomandi core builtin dispatchati internamente),
`NO_CURL` (niente trasporto http/https), `NO_EXPAT`,
`NO_OPENSSL`, `NO_GETTEXT`, `NO_ICONV`, `NO_PERL`,
`NO_PYTHON`, `NO_TCLTK` (niente gitk/git-gui/send-email/
svn/p4), `NO_REGEX=NeedsStartEnd` (musl senza
`REG_STARTEND`: regex bundled di git), zlib unica
dipendenza linkata statica. Template e comandi dashed
esterni non installati (`git init --template=` nella
prova). Prova: self-test M6, uid/gid 1000,
`busybox sh /etc/git-test.sh` su repository vero in
`/home/gittest` su TushiFS, output ed exit assertiti
in-script, exit **55**, marker `COMPAT-GIT-OK`, cleanup
completo.

| Operazione | Prova | Esito |
|---|---|---|
| `--version` | `git version 2.47.1` esatta | PASS |
| `init -b main --template=` | HEAD `ref: refs/heads/main` | PASS |
| `config user.name/user.email` | set locale + read-back esatto | PASS |
| `add` + `status --porcelain` | `A  hello.txt`, `A  sub/deep.txt` | PASS |
| `commit -m` | root-commit su main, oggetti zlib su TushiFS | PASS |
| `log --format=%s/%an/%ae`, `cat-file -t`, `rev-parse` | subject/autore esatti, tipo commit, hash 40 hex | PASS |
| `status` pulito | porcelain vuota + `working tree clean` | PASS |
| `diff` + `checkout --` | `+third line` nel diff, restore esatto | PASS |
| `branch`/`checkout` + 2o commit | lista branch, HEAD switch, file assente su main | PASS |
| `merge feature` | fast-forward, 2 commit in log, status pulito | PASS |
| `fsck --strict` | object store integro | PASS |
| `clone https://…` | rifiutato (NO_CURL, helper assente), mai fake | PASS (negativo) |

Nessun ENOSYS da git nel log seriale: nessun fix syscall
guidato da questo track. Fix kernel guidato: git e' la
prima main image oltre 2 MiB, la sua prima exec allocava
il secondo page-table kernel della finestra scratch exec
(mai liberato, per design) e l'accounting frame esatto M6
lo riportava come leak di 1 frame; `process_exec_warmup`
ora pre-crea entrambi i PT di ogni finestra scratch
(EXEC_IMAGE_MAX 4 MiB), accounting stretto invariato.
Limiti dichiarati: trasporto http/https/ssh, clone/fetch/
push remoti, credential helper, gitk/git-gui/send-email/
svn/p4/instaweb, template di init, comandi dashed esterni
e hook di esempio NOT TESTED (non buildati/installati per
configurazione dichiarata sopra); clone locale da path,
packfile/gc/repack, worktree/submodule e repo SHA-256
NOT TESTED in questo track. Hardlink TushiFS assenti
(`linkat` EPERM): git usa il fallback rename dichiarato in
`finalize_object_file`, provato dai commit sopra.

## CPython reale (SWARM2 track C, statico musl)

CPython **3.12.12** ufficiale
(`https://www.python.org/ftp/python/3.12.12/Python-3.12.12.tgz`,
SHA-256 `487c908d…79b` pinnato + MD5 ufficiale python.org
`4fcf63ee…a681`, entrambi verificati a ogni build, PSF
License: `docs/THIRD-PARTY.md`), cross-build musl statico
(`-Oz`, niente unwind tables/docstrings; LTO pieno misurato
piu' grande e lento, non usato) da
`tests/linux-compat/python/build-python.sh` +
`Setup.local` (moduli essenziali built-in: `math`, `_json`,
`_struct`, `_random`, `_bisect`, `_heapq`,
`_queue`, `_contextvars`, `binascii`, hash built-in
`_md5/_sha1/_sha2/_sha3/_blake2`, `fcntl`, `select`,
`_socket`, `_posixsubprocess`). Nessun sorgente/binario
CPython nel repo: fetch+checksum in `build/python-cache/`
(`PYTHON_TARBALL=` per cache offline, checksum sempre
imposti; host build-python 3.12 richiesto, assenza =
failure rumorosa). Stdlib subset (69 file,
`stdlib-files.txt`) come zip stored di .pyc hash-based
(niente zlib, niente compile sorgenti a import) in
`/usr/lib/python312.zip`, trovato dal `sys.path` compilato
`--prefix=/usr` senza env var (landmark reali
`/usr/lib/python3.12/os.py` + dir `lib-dynload/` vuota,
richiesti da getpath); moduli frozen (`os`, `io`,
`codecs`, `abc`, `stat`, `posixpath`, `importlib.*`,
`runpy`, `zipimport`, `site`) nel binario.

| App | Prova | Exit |
|---|---|---|
| python3 (`/bin/python3`, 4170192 B) + zip (1512246 B) | interprete vero esegue `/usr/share/python/selftest.py`: str/list/dict/set/classi/ereditarieta'/generatori/eccezioni esatti (PYTHON-CORE-OK), `json` round-trip + `re` search/sub/findall (PYTHON-JSON-RE-OK), `os`/`sys`/`io` file su TushiFS write/read/rename/unlink/listdir + environ/uid/pid (PYTHON-OS-IO-OK), `math`, `hashlib` sha256/md5/sha1 digest esatti, `random` seedato sequenza esatta, `datetime`, `collections` (PYTHON-STDLIB-OK), `subprocess` fork+exec `/bin/busybox echo` stdout catturato (PYTHON-SUBPROCESS-OK); PYTHON-APP-OK, kernel COMPAT-PYTHON-OK | 54 |

Limiti dichiarati: **niente dlopen** (binario statico:
estensioni C fuori dal set built-in non caricabili);
assenti `_ssl`/`_hashlib` (niente OpenSSL musl; hashlib
usa gli hash built-in), `_ctypes` (niente libffi),
`zlib`/`_bz2`/`_lzma`, `_decimal`, `pyexpat`,
`unicodedata` (traceback con sorgenti non-ASCII puo'
fallire), codec CJK, `_sqlite3`, `_tkinter`, `_curses`,
`readline`, `_dbm`, `_uuid`, `_multiprocessing`,
`_asyncio`, e per taglia `array`, `cmath`, `_csv`,
`_pickle`, `_opcode`, `mmap`, `resource`, `termios`,
`grp`, `_tracemalloc`, `_typing`, `pwd`, `_datetime`
(`datetime.py` usa il fallback pure-Python `_pydatetime`
nello zip). Stdlib fuori dal
subset = `ModuleNotFoundError` onesto; niente
pip/ensurepip/venv. Taglia: il binario strippato
(4624848 B) supera il max file TushiFS v1 (4243456 B) e
l'EXEC_IMAGE_MAX kernel (4 MiB, kernel/process.c),
niente double-indirect); `shrink_python.py` rimuove le
pagine intere della copia `initial` dello stato runtime
(duplicato byte-identico di `_PyRuntime`, letto solo a
re-inizializzazione in-process dopo Py_Finalize(), mai in
un interprete single-run: costo dichiarato nello script),
split del PT_LOAD RW con zero-fill del loader; risultato
4170192 B, asserito da `make python-verify`. Fix kernel
guidati: stack main 32->256 KiB (CPython overflowava in
startup) e tracking frame per-processo riusa slot liberati
(churn mmap/munmap esauriva gli 8192 slot -> ENOMEM con
frame liberi) e warmup scratch exec anche a +2 MiB
(prima immagine main >2 MiB: 1 frame PT kernel
trattenuto = leak apparente); immagine disco 16->32 MiB. L'installer
copia python3 + python312.zip + os.py landmark +
lib-dynload/.keep + selftest nel sistema installato
(SWARM3 track D integrato, vedi "Sistema installato").

## Stack grafico/font cairo (SWARM3 track C, GTK-prep)

Stack reale upstream statico musl, sorgenti ufficiali
pinnate + SHA-256 verificato a ogni build da
`tests/linux-compat/cairo/build-cairo.sh` in
`build/cairo-cache/` (niente sorgenti/binari/font
committati; `CAIRO_TARBALL_DIR=` per cache offline con
checksum sempre imposto). Versioni: cairo **1.16.0**,
pixman **0.42.2**, fontconfig **2.15.0**, freetype
**2.13.3**, expat **2.6.4**, libpng **1.6.43**, zlib
**1.3.1**, font DejaVu Sans **2.37**
(`/usr/share/fonts/DejaVuSans.ttf`, 757076 B, sha256
pinnato anche sul .ttf estratto). Pinning dichiarato:
sono le ultime release con `configure` autotools nel
tarball (cairo/pixman/fontconfig piu' nuove sono
meson-only; meson/ninja non sono nella toolchain CI),
non un claim "ultime upstream". Licenze/provenienza:
THIRD-PARTY.md. Host build tools aggiuntivi: pkg-config,
gperf (fontconfig genera `fcobjshash.h`), unzip; CI li
installa, assenza = build fallisce rumorosamente.
Superficie: cairo image/PNG/FreeType/fontconfig only
(niente Xlib/XCB/GL/PDF/PS/SVG/gobject), freetype senza
harfbuzz/brotli/bzip2, fontconfig su expat (no libxml2),
config nostra minima `/etc/fonts/fonts.conf` (una dir
font, cache in `/home/.cache/fontconfig`, alias
sans-serif/serif/monospace -> DejaVu Sans, niente conf.d).

| App | Prova | Exit |
|---|---|---|
| cairo-test (`/bin/cairo-test`, 2594744 B) | versioni pinnate asserite a runtime; fontconfig (expat parse di fonts.conf + scan/cache su TushiFS) matcha "DejaVu Sans" -> `/usr/share/fonts/DejaVuSans.ttf` esatto, font set sistema >=1; cairo image surface 320x200 ARGB32 (pixman): rettangolo rosso, cerchio blu, linea verde, gradiente, testo "Tushi" via cairo-ft/fontconfig+freetype; pixel esatti asseriti (bianco/rosso/blu/gradiente, 516 px scuri nel run di testo); PNG scritto su TushiFS `/home/cairo-test.png` (3389 B), secondo render byte-identico (hash FNV PNG `89077e7b87d226f4`, superficie `019a04499c8aad82`), PNG riaperto via cairo/libpng con dimensioni/pixel/hash riverificati; marker CAIRO-FONTCONFIG/PIXEL/PNG/APP-OK, COMPAT-CAIRO-OK in M6 | 55 |

Limiti dichiarati: **GTK NOT TESTED** (questo e' lo stack
grafico/font su cui GTK si appoggerebbe: niente
glib/gobject/pango/gdk, niente surface Wayland/X11,
solo image surface in memoria + PNG su file); niente
harfbuzz (shaping complesso/bidi NOT TESTED, testo latino
semplice via cairo-ft toy API `cairo_show_text`), un solo
font/una sola famiglia installata, niente conf.d di
sistema, cache fontconfig provata su un font; backend
cairo PDF/PS/SVG/GL/XCB non compilati = NOT TESTED.
Fallback provati in-guest: `fstatfs` ENOSYS x2 da
fontconfig (cache dir check) e `link` EPERM (niente
hardlink TushiFS) con pubblicazione cache via rename;
la cache fontconfig su TushiFS viene creata al primo
run e riusata (mmap MAP_SHARED del file cache) ai
successivi, hash PNG identico in entrambi i casi.
Claim solo per l'app nominata sopra.

## App glibc dinamiche (track C, gcc host, ld-linux reale)

| App | Tipo/librerie | Prova | Exit |
|---|---|---|---|
| glibc-hello | PIE, PT_INTERP /lib64/ld-linux-x86-64.so.2, DT_NEEDED libc.so.6 (versioni GLIBC_2.x) | printf/snprintf/puts, getuid, getauxval PAGESZ, uname TushiOS 0.14.0, malloc, IFUNC memcpy/strlen, GLIBC-HELLO-OK | 51 |
| glibc-fileio | come sopra | stdio fopen/fprintf/fgets/fseek/ftell, stat/access/unlink, malloc/calloc/realloc 64 alloc + 1-2 MiB pattern, qsort, %f snprintf/sscanf, getenv, mincore presente/ENOMEM/EINVAL, copy_file_range esatto+offset+flags EINVAL+/dev/zero e /proc EINVAL (audit G), GLIBC-FILEIO-OK | 52 |
| glibc-pthread | come sopra | 4 thread mutex contatore esatto 40000, condvar broadcast, __thread exe (DTV ld-linux), join, GLIBC-PTHREAD-OK | 53 |
| sed-sys | `/usr/bin/sed` host NON modificato (copia build-time) + libacl/libselinux/libc | `sed -n s/Tushi/GLIBC-SED-OK/p /etc/motd` -> "Benvenuto su GLIBC-SED-OK OS NEXT"; statfs vero da glibc2 | 0 |
| grep-sys | `/usr/bin/grep` host NON modificato + libpcre2/libc | `grep Benvenuto /etc/motd` -> riga motd; mincore vero, sigaltstack vero da glibc2 | 0 |
| glibc-dlopen | PIE libc.so.6 + libglibctest.so (build locale) + libm/libnss_files host | dlopen libglibctest.so (ctor, __thread TLS modulo dlopen, dlsym funzione+dato, dladdr, dlclose), dlopen libm.so.6 per soname cos(0)=1, NSS files: getpwnam tushi uid/gid 1000 home /home shell /bin/sh, getpwuid 0 root, getgrnam/getgrgid, utente inesistente NULL; GLIBC-DLOPEN-OK | 54 |
| glibc-syscall | come sopra | statfs/fstatfs geometria reale (bsize 4096, blocchi/liberi, namelen 48, ENOENT/EBADF), sendfile file->file offset esplicito/NULL + file->pipe byte esatti, sigaltstack install/query/disable + handler SA_ONSTACK provato sull'altstack + ENOMEM/EINVAL, locale C.UTF-8 da /usr/lib/locale/C.utf8 reale (CODESET UTF-8, mbrtowc/wcrtomb/towupper); GLIBC-SYSCALL-OK | 55 |
| glibc-pthread2 | come sopra | barrier 4 thread x 50 round (serial=50), rwlock lettori concorrenti (barrier dentro rdlock)+writer, spinlock 40000, once=1, key+dtor x4, sem producer/consumer 100, mutex ricorsivo, trylock EBUSY, cond timedwait ETIMEDOUT, stacksize 256KiB, cancel deferito+cleanup; GLIBC-PTHREAD2-OK | 56 |
| ls-sys | `/usr/bin/ls` host NON modificato + libselinux/libc | `ls -1 /etc` elenca passwd/nsswitch.conf/motd | 0 |
| cat-sys | `/usr/bin/cat` host NON modificato + libc | `cat /etc/motd` e `cat /home/glibc2-dir/copy.txt` (copia cp) | 0 |
| head-sys | `/usr/bin/head` host NON modificato + libc | `head -n 1 /etc/passwd` -> riga root | 0 |
| wc-sys | `/usr/bin/wc` host NON modificato + libc | `wc -c /etc/motd` -> `27 /etc/motd` | 0 |
| mkdir-sys | `/usr/bin/mkdir` host NON modificato + libselinux/libc | `mkdir /home/glibc2-dir` | 0 |
| cp-sys | `/usr/bin/cp` host NON modificato + libselinux/libacl/libattr/libc | `cp /etc/motd /home/glibc2-dir/copy.txt` (contenuto riletto da cat-sys) | 0 |
| mawk-sys | `/usr/bin/mawk` host NON modificato + libm/libc | `mawk -F: '{print $1}' /etc/passwd` -> root/tushi | 0 |
| rm-sys | `/usr/bin/rm` host NON modificato + libc | `rm /home/glibc2-dir/copy.txt`, `rm -d /home/glibc2-dir` (cleanup idempotente) | 0 |

Binari scelti per costo dipendenze (SWARM2 track E): sort NON
incluso dichiarato (libcrypto 5,3 MiB > spazio libero disco
16 MiB), gawk NON incluso (readline/mpfr/gmp/tinfo/sigsegv;
mawk copre awk con solo libm). Nessuna claim oltre le
invocazioni nominate sopra.

Limitazioni per app: vedi limiti dichiarati in
LINUX_RUNTIME.md (MAP_SHARED file/memfd limiti M16/M20, robust
owner-death, /proc senza self/exe+fd+maps; socket
AF_UNIX/AF_INET loopback provati da app musl track D, non da
app glibc nominate). Superficie syscall esercitata: tabella
in LINUX_SYSCALL_STATUS.md (colonna Test).

## Sistema installato completo (SWARM3 track D)

L'installer ring 3 (`apps/installer.c`) copia sul disco
installato, oltre al sistema nativo, l'userspace Linux vero
che il live contiene: `/bin/busybox` 1.37.0 + link applet
(ash/echo/ls/cat/mkdir/rm/cp/mv/grep/egrep/fgrep/sed/wc/
head/tail/printf/test/true/false/pwd/env/id/uname/date/tr/
touch/sleep; `sh` resta la shell nativa, ash e' `/bin/ash`),
GNU make/tar/gzip, curl 8.11.1 HTTPS (mbedTLS) + bundle CA
Mozilla `/etc/ssl/certs/ca-certificates.crt` (path default
compilato), Lua 5.4.8 + `/usr/share/lua/selftest.lua`,
SQLite 3.50.4 CLI, CPython 3.12.12 `/bin/python3` +
`/usr/lib/python312.zip` + `/usr/lib/python3.12/os.py` +
`lib-dynload/.keep` + `/usr/share/python/selftest.py`, git
2.47.1 (builtin, NO_CURL dichiarato), cairo-test (stack
cairo/pixman/fontconfig/freetype) + DejaVuSans.ttf +
`/etc/fonts/fonts.conf`, tool glibc di sistema sed/grep +
glibc2 ls/cat/cp/mkdir/rm/head/wc/mawk (`*-sys`),
`/lib/ld-musl-x86_64.so.1` + `/lib/libc.so`
(+ symlink `/usr/lib/libc.so`), `/lib64/ld-linux-x86-64.so.2`
+ libc.so.6/libpcre2/libacl/libselinux/libattr/libm/
libnss_files/libgcc_s in `/lib/x86_64-linux-gnu/` + locale
C.utf8, skeleton FHS con /etc, /proc, /dev (overlay kernel).
Preflight prima di cancellare: ogni file
stat'ato, cap per-file TushiFS (~4 MiB) e payload totale vs
root (cap 240 MiB TushiFS v1, +8 MiB slack) verificati; disco
troppo piccolo = rifiuto prima della GPT.

Prova end-to-end nel boot test (`tests/boot_m9m10.py`):
install su disco virtuale blank, reboot dal solo disco
installato, `run /bin/busybox sh
/etc/installed-linux-check.sh` (diagnostico spedito
nell'installato, uid 1000) asserisce output+exit di applet
link, ash, /proc/version, /dev/null, make (recipe ash),
tar+gzip roundtrip, curl version HTTPS/mbedTLS + bundle CA
presente (>50 cert), make version, Lua selftest (exit 51),
SQLite DB reale, sed/grep/ls/mawk glibc via ld-linux
installato, CPython selftest spedito (exit 54,
PYTHON-APP-OK), git init/config/add/commit/log/status
pulito/fsck su repo vero, cairo-test render testo
fontconfig/DejaVu -> PNG (exit 55, CAIRO-APP-OK), touch,
ld-musl diretto (banner, exit 1): marker
`INSTALLED-LINUX-OK` + `[exit 0]` (sotto-marker
INSTALLED-PYTHON/GIT/CAIRO/CA-BUNDLE/CURL-HTTPS/TOUCH-OK).

Limiti dichiarati: binari zip/unzip NON installati perche'
non esistono nell'userspace live (BusyBox senza unzip;
archivio = tar+gzip; python312.zip e' la stdlib CPython,
non un tool zip); cert CA di test M17
(`/etc/ssl/certs/tushi-test-ca.crt`) NON installato:
ancora di fiducia fixture build-time, mai spedita; curl su
installato provato version+CA (HTTPS verificato vs peer e
fetch loopback provati su live, nessun server sul boot
installato; Internet reale NOT TESTED); git senza trasporto
https (NO_CURL, come live); ld-musl provato a esecuzione
diretta, nessuna app musl-dinamica di sistema spedita (le
app installate sono statiche musl o glibc); fixture di test
(musl-*, glibc-hello/fileio/pthread/dlopen/syscall/pthread2,
sqlite-test, tools-httpd, script busybox/tools/git/
curl-https) restano live-only; hardware reale NOT TESTED,
solo immagini QEMU.
