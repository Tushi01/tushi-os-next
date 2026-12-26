# Development status

SWARM3 track A timestamp FS veri integrato (rebase union)
su `442e894` (WAYLAND2 client libwayland 1.22.0 vero +
xdg-shell + libffi, musl statico /bin/musl-wayland-real
exit 41, su main `24cfd08`: SWARM2 track C CPython
3.12.12 musl statico COMPAT-PYTHON-OK su `4aa7c5c`,
track E glibc2 su `30692cc` track D tool su main M17:
M16 processi + audit swarm2 G + M17 networking/TLS):
atime/mtime/ctime reali TushiFS (tail reserved inode,
immagini vecchie epoch->veri), realtime ancorato RTC+PIT
monotono, utimensat/futimens/utimes/utime con permessi
Linux, stat/statx con tempi, BusyBox touch, GNU make
rebuild-by-mtime vero in-guest (touch sorgente -> rebuild
selettivo, senza -> up-to-date), tar restore mtime senza
-m, musl-timestamps exit 55. Tabella M13-M20 sotto.
Baseline dopo integrazione timestamp su main 6859b6f:
**host 1084 PASS / 0 FAIL** (17 suite; 1061 base +23 check
timestamp host incl. 3 relatime PR19 round3),
**boot 188/0/0** (187 base +1 check timestamps).
Internet reale/slirp egress NOT TESTED.

Track E hardening integrato (rebase union su main 6859b6f):
DRBG HMAC-SHA256 per getrandom//dev/random/AT_RANDOM, seed
RDSEED/RDRAND se CPUID li dichiara (256 bit; QEMU harness
`+rdrand,+rdseed,+smap,+smep`, TCG backed da host getrandom)
altrimenti weak-jitter dichiarato (misurato distinct 5-9,
stima 1 bit, NON CSPRNG); ASLR per-exec stack 18 bit / mmap
28 bit / PIE+interp ~17 bit; SMAP/SMEP CR4 se CPUID li
dichiara, stac/clac solo in copy_user_chunked. Prova:
musl-hardening exit 56 (finestre, exec-self diverso,
puntatori ostili EFAULT) + stage M6 completo verde in boot
mirato (musl/BusyBox/tools/glibc/desktop) in entrambe le
configurazioni CPU; integrazione su main 6859b6f: host
**1103 PASS / 0 FAIL** (18 suite, 1084+19 random), build
rc=0, boot mirato disco M6 completo con marker hardening/
random/ASLR + timestamps/python/glibc/tools/busybox.
Baseline gate: **boot 189/0/0** (188+1 hardening); suite
boot completa 189 NOT TESTED in locale, gate CI.
Dettaglio e limiti: SECURITY.md.

SWARM3 track F curl HTTPS integrato (rebase union su
350b7e3 hardening su main 6859b6f): curl 8.11.1 HTTPS vero (mbedTLS 3.6.2
pin M17, CA bundle Mozilla cacert-2026-12-03 pinnato+
SHA-256 in /etc/ssl/certs/ca-certificates.crt default
compilato) sopra SWARM2 track D tool (GNU make/tar/gzip +
curl statici musl, COMPAT-TOOLS-OK). Baseline: **host
1103 PASS / 0 FAIL** (18 suite, track F +0 host), **boot
194/0/0** (189 +5 check curl-https: GET verificato
200/body esatto vs peer locale, wrong-host, CA non fidata
e bundle-default-vs-test-CA rifiutati exit 60, script exit
55). Internet reale/slirp egress NOT TESTED: HTTPS provato
solo vs peer harness locale.
SWARM3 track B git reale integrato (rebase union su
`f905c62` curl-https/hardening/timestamp/WAYLAND2/
CPython/glibc2/tools/M17): git 2.47.1 + zlib 1.3.1
statici musl, NO_CURL/NO_EXPAT/NO_OPENSSL dichiarati,
COMPAT-GIT-OK. Tabella M13-M20 sotto.
Baseline: **host 1103 PASS / 0 FAIL** (18 suite, track B
+0 host), **boot 195/0/0** (194 base +1 check git; su
base originaria `30692cc` era host 1037, boot 183/0/0). Internet reale/slirp egress
NOT TESTED; trasporto git http/https/ssh NOT TESTED
(NO_CURL dichiarato, clone https rifiutato in prova).
SWARM3 track C stack grafico/font integrato (rebase union
su `a00a587` git/curl-https/hardening/timestamp/WAYLAND2/
CPython/glibc2/tools/M17): cairo 1.16.0 + pixman 0.42.2 +
fontconfig 2.15.0 + freetype 2.13.3 + expat 2.6.4 +
libpng 1.6.43 + zlib 1.3.1 + DejaVu Sans 2.37, statici
musl, COMPAT-CAIRO-OK, GTK-prep: GTK NOT TESTED.
Baseline: **host 1103 PASS / 0 FAIL** (18 suite, track C
+0 host), **boot 196/0/0** (195 base a00a587 +1 check
cairo; su base originaria `30692cc` era host 1037,
boot 183/0/0). Prova integrazione locale su a00a587:
host completa 1103/0, build rc=0 (disk 48 MiB,
4015/12190 blocchi liberi), boot mirato M6 con marker
CAIRO-FONTCONFIG/PIXEL/PNG/APP-OK + COMPAT-CAIRO-OK,
pixel dark=516, pnghash=89077e7b87d226f4, frames
50956 dopo COMPAT-CAIRO-OK; suite boot completa 196
NOT TESTED in locale, gate CI. Internet reale/slirp egress NOT
TESTED.
Dettaglio finding: SECURITY.md. Dettaglio syscall/runtime/app:
LINUX_SYSCALL_STATUS.md, LINUX_RUNTIME.md,
LINUX_APPLICATION_MATRIX.md, LINUX_COMPATIBILITY_STATUS.md.

SWARM3 track D (sistema installato completo), integrato su
base b36aca6 (main, cairo f697de9 +2 fix CI staging/
zlib-fetch; python/git/cairo/curl-https/timestamps/
hardening): l'installer copia l'userspace Linux vero
(BusyBox+link applet incl. touch/sleep, make/tar/gzip,
curl HTTPS+bundle CA Mozilla, Lua, SQLite, CPython 3.12 +
python312.zip, git 2.47.1, cairo-test+font DejaVu+
fonts.conf, tool glibc sed/grep+glibc2, ld-musl/libc.so,
ld-linux+lib glibc+locale, FHS /etc//proc//dev), preflight
payload/cap per-file vs root prima di cancellare; prova:
install su disco virtuale, reboot da installato,
`/etc/installed-linux-check.sh` uid 1000 con marker
INSTALLED-LINUX-OK + exit 0 nel boot test (sotto-marker
PYTHON/GIT/CAIRO/CA-BUNDLE/CURL-HTTPS/TOUCH; payload
25 MiB, root 86 MiB su disco virtuale 128 MiB; copia lenta
sotto TCG, wait boot test alzato a 600s). Esclusioni dichiarate: binari
zip/unzip assenti dal live, cert CA di test M17 mai spedito,
fixture di test live-only. Prove integrazione: host
1103 PASS/0 FAIL (18 suite, conteggio CI), boot mirato
installer PASS (install 128 MiB + reboot da solo disco
installato + check completo, tutti i sotto-marker);
boot 197 attesi (196 base +1 check installed-linux),
suite boot completa NON rieseguita in integrazione (gate
CI); osservato 2x in boot live mirato un TOOLS-FAIL
tar-mtime-restore preesistente su base (M6, non file
installer), da riverificare a suite completa/CI.
Dettaglio: LINUX_APPLICATION_MATRIX.md, installer/README.md.

## Tabella M13-M20 (stato / prova / gap)

| M | Stato | Prova nominata | Gap dichiarato |
|---|---|---|---|
| M13 musl runtime | IMPLEMENTATO+TESTATO (QEMU) | 8 app statiche exit 31-38, 4 dinamiche ld-musl 41-44, static-PIE 45, interp load_min 47, negativi PT_INTERP | dlopen statico rifiutato da musl; robust owner-death non recuperata |
| M14 userspace | IMPLEMENTATO+TESTATO (QEMU) | musl-userspace exit 46: FHS, /dev, /proc, symlink, sticky | /proc self/exe+fd+maps+environ ENOENT, snapshot a open, tty senza termios, hardlink EPERM, niente birth time |
| M15 ecosystem/BusyBox | PARZIALE+TESTATO (app nominate) | BusyBox 1.37.0 statico musl exit 48 (ash+applet elencati in matrice), Lua 5.4.8 exit 51, SQLite 3.50.4 exit 52 + persistenza | coreutils complete NO, CPython 3.12.12 statico musl exit 54 (moduli essenziali built-in, niente dlopen, stdlib subset zip; matrice), BusyBox non installato dall'installer, applet rete/init/vi/tar NOT TESTED (touch/sleep provati), SQLite WAL NO |
| M16 ABI/IPC + processi | IMPLEMENTATO+TESTATO (subset) | musl-epoll 48, musl-unix 49 (stage G audit: identity/perms), musl-inet 50; epoll/eventfd/timerfd/signalfd/select/pselect veri; musl-jobctl 54 (146 check): pgid/sid+setpgid/setsid regole Linux, stop/cont vero WUNTRACED/WCONTINUED, kill/wait per gruppo, waitid P_PGID, tty fg TIOCGPGRP/TIOCSPGRP+SIGTTIN/SIGTTOU, MAP_SHARED file page-cache+msync/writeback, shm_open POSIX, futex/mutex process-shared | SCM_RIGHTS solo memfd/pipe verso bridge Wayland, max 4 fd/sendmsg, fd anche server->client keymap/clipboard (generico EINVAL), pool 32 oggetti, dgram <=1024 B, ring 4 KiB, epoll 32 entry; job control senza termios/TOSTOP/controlling-tty per sessione/SIGHUP gruppo orfano, WNOWAIT EINVAL; MAP_SHARED anon/FIXED ENOSYS, solo file regolari max 4MiB/8 mapping, munmap shared whole-mapping, oltre EOF zeri non SIGBUS, read/write incoerenti fino a writeback, shm /tmp/.shm-* persiste a reboot e /dev/shm non listabile |
| M17 networking/TLS | IMPLEMENTATO+TESTATO (QEMU, peer harness) | musl-net exit 53: TCP/UDP esterni persistenti vs peer 10.0.2.2/10.0.2.3, DNS getaddrinfo UDP, refused/RST/timeout/opzioni; musl-tls exit 54: TLS 1.3 Mbed TLS 3.6.2, verifica catena+hostname, wrong-host rifiutato; curl 8.11.1+mbedTLS exit 55: HTTPS GET verificato vs peer locale, wrong-host/CA non fidata/bundle Mozilla vs test-CA rifiutati | Internet reale/slirp egress NOT TESTED, listen esterno EOPNOTSUPP, dgram esterno <=1472B senza frammentazione, ring 4 KiB, niente probe keepalive |
| M18 musl CLI | PARZIALE+TESTATO (app nominate) | BusyBox ash/applet, Lua, SQLite CLI --version | nessuna suite coreutils nominata oltre BusyBox, shell POSIX di sistema assente (ash solo via BusyBox di prova), locale/keymap assenti |
| M19 glibc | PARZIALE+TESTATO (app nominate) | glibc-hello/fileio/pthread exit 51-53 via ld-linux reale, sed/grep di sistema non modificati exit 0; glibc2: dlopen/NSS exit 54, statfs/fstatfs/sendfile/sigaltstack veri exit 55, pthread2 exit 56, coreutils/mawk sistema exit 0, locale C.UTF-8 reale | niente ld.so.cache/localtime, altre locale/backend NSS NOT TESTED, sort/gawk esclusi dichiarati, nessuna claim generica |
| M20 Wayland | PARZIALE+TESTATO (subset) | host 52 check, musl-wayland grezzo exit 39 + musl-wayland-real libwayland 1.22.0/xdg-shell/libffi musl statico exit 41: 7 globals, wl_output v4, seat v7 keymap xkb, subsurface, clipboard self round-trip, maximize/resize+restore, input evdev, screendump checker+subsurface | toolkit GTK/Qt/Firefox e client terzi NOT TESTED, xkbcommon guest NOT TESTED, niente dmabuf/popup/drag&drop/touch/axis, una finestra+una subsurface/client, clipboard cross-client solo host-side |
| M14 userspace | IMPLEMENTATO+TESTATO (QEMU) | musl-userspace exit 46: FHS, /dev, /proc, symlink, sticky | /proc self/exe+fd+maps+environ ENOENT, snapshot a open, tty senza termios, hardlink EPERM, timestamp ENOSYS |
| M15 ecosystem/BusyBox | PARZIALE+TESTATO (app nominate) | BusyBox 1.37.0 statico musl exit 48 (ash+applet elencati in matrice), Lua 5.4.8 exit 51, SQLite 3.50.4 exit 52 + persistenza | coreutils complete NO, Python NOT TESTED, applet rete/init/vi/tar/touch NOT TESTED, SQLite WAL NO |
| M16 ABI/IPC + processi | IMPLEMENTATO+TESTATO (subset) | musl-epoll 48, musl-unix 49 (stage G audit: identity/perms), musl-inet 50; epoll/eventfd/timerfd/signalfd/select/pselect veri; musl-jobctl 54 (146 check): pgid/sid+setpgid/setsid regole Linux, stop/cont vero WUNTRACED/WCONTINUED, kill/wait per gruppo, waitid P_PGID, tty fg TIOCGPGRP/TIOCSPGRP+SIGTTIN/SIGTTOU, MAP_SHARED file page-cache+msync/writeback, shm_open POSIX, futex/mutex process-shared | SCM_RIGHTS solo memfd verso Wayland (generico EINVAL), pool 32 oggetti, dgram <=1024 B, ring 4 KiB, epoll 32 entry; job control senza termios/TOSTOP/controlling-tty per sessione/SIGHUP gruppo orfano, WNOWAIT EINVAL; MAP_SHARED anon/FIXED ENOSYS, solo file regolari max 4MiB/8 mapping, munmap shared whole-mapping, oltre EOF zeri non SIGBUS, read/write incoerenti fino a writeback, shm /tmp/.shm-* persiste a reboot e /dev/shm non listabile |
| M17 networking/TLS | IMPLEMENTATO+TESTATO (QEMU, peer harness) | musl-net exit 53: TCP/UDP esterni persistenti vs peer 10.0.2.2/10.0.2.3, DNS getaddrinfo UDP, refused/RST/timeout/opzioni; musl-tls exit 54: TLS 1.3 Mbed TLS 3.6.2, verifica catena+hostname, wrong-host rifiutato | Internet reale/slirp egress NOT TESTED, listen esterno EOPNOTSUPP, dgram esterno <=1472B senza frammentazione, ring 4 KiB, niente probe keepalive |
| M18 musl CLI | PARZIALE+TESTATO (app nominate) | BusyBox ash/applet, Lua, SQLite CLI --version, GNU make/tar/gzip + curl HTTPS exit 54/55, git 2.47.1+zlib exit 55 (init/config/add/commit/log/status/diff/branch/checkout/merge/fsck) | nessuna suite coreutils nominata oltre BusyBox, shell POSIX di sistema assente (ash solo via BusyBox di prova), locale/keymap assenti, git senza trasporto http/https/ssh (NO_CURL) |
| M19 glibc | PARZIALE+TESTATO (app nominate) | glibc-hello/fileio/pthread exit 51-53 via ld-linux reale, sed/grep di sistema non modificati exit 0 | statfs/sigaltstack/sendfile ENOSYS con fallback, niente ld.so.cache/NSS/locale archive, dlopen moduli glibc NOT TESTED, nessuna claim generica |
| M20 Wayland | PARZIALE+TESTATO (subset) | host 31 check, musl-wayland exit 39: finestra vera, configure/ack, frame/release, input evdev, screendump pattern | libwayland/client terzi NOT TESTED, niente wl_output/keymap/dmabuf/popup/subsurface/clipboard, una finestra/client, resize WM provato solo host-side |

Oltre M20 (GTK/Qt/D-Bus/Mesa/Firefox, hardware reale, xHCI/HDA,
journaling, chiavi produzione, login): PIANIFICATO/NOT TESTED,
nessuna claim. Numerazione: M15-M20 sopra e' quella coerente
con la missione Linux-first in coda; i track swarm (D IPC,
E app, C glibc, F Wayland) sono i veicoli, non milestone.

## Audit swarm2 G: finding chiusi

HIGH: dgram AF_UNIX sendto senza perm check; connect su file
socket sostituito (unlink+0777) bypassava chmod 000; bind su
symlink dangling creava il target; target dgram/connect non
pinnato (close+reuse aliasing); overflow signed in
wl_shm_pool.create_buffer (trovato dal fuzz UBSan).
MEDIUM: SCM_RIGHTS queue leak su sendmsg fallita; titolo
Wayland con control byte (marker forging seriale); comm /proc
con delimitatori; copy_file_range su /dev/zero e /proc;
memfd_create nome non validato; /proc/self = tid invece di tgid.
Regressioni: musl-unix stage G (62-81), musl-wayland SCM/memfd,
glibc-fileio copy dev/proc, musl-userspace thread self-link,
host wayland title-sanitised. Fuzz host 620k -> 920k input
(+100k sockaddr, +100k proc/dev, +100k wayland-wire).
Residui LOW dichiarati in SECURITY.md, non corretti qui.

Prossimo gap oltre M17: coreutils musl nominate una a una,
/proc/self/exe+fd se serve a ldso/BusyBox, getdents oltre 64
entry, fd oltre 32 se BusyBox lo richiede, MAP_SHARED anonimo
se process-shared richiesto. Internet reale/slirp egress
NOT TESTED (M17 provato vs peer harness).
