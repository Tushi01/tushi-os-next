# Development status

Audit swarm2 track G (2026-12-26) su base `294669c`,
integrato (rebase union) su main `1354619` con M16 processi
(pgid/job control/MAP_SHARED file/shm POSIX, musl-jobctl
exit 54): tabella M13-M20 verificata contro il codice reale,
claim stale rimossi dai 5 doc Linux, review avversaria delle
superfici swarm (IPC socket, memfd/MAP_SHARED, symlink/proc/dev,
glibc loader, Wayland bridge), fuzz esteso.
Baseline dopo integrazione: **host 1033 PASS / 0 FAIL**
(17 suite; 1026 main +1 wayland title +6 fuzz audit G),
**boot 171/0/0** (170 +1 check M16 processi; regressioni
audit dentro le app nominate esistenti).
Dettaglio finding: SECURITY.md. Dettaglio syscall/runtime/app:
LINUX_SYSCALL_STATUS.md, LINUX_RUNTIME.md,
LINUX_APPLICATION_MATRIX.md, LINUX_COMPATIBILITY_STATUS.md.

## Tabella M13-M20 (stato / prova / gap)

| M | Stato | Prova nominata | Gap dichiarato |
|---|---|---|---|
| M13 musl runtime | IMPLEMENTATO+TESTATO (QEMU) | 8 app statiche exit 31-38, 4 dinamiche ld-musl 41-44, static-PIE 45, interp load_min 47, negativi PT_INTERP | dlopen statico rifiutato da musl; robust owner-death non recuperata |
| M14 userspace | IMPLEMENTATO+TESTATO (QEMU) | musl-userspace exit 46: FHS, /dev, /proc, symlink, sticky | /proc self/exe+fd+maps+environ ENOENT, snapshot a open, tty senza termios, hardlink EPERM, timestamp ENOSYS |
| M15 ecosystem/BusyBox | PARZIALE+TESTATO (app nominate) | BusyBox 1.37.0 statico musl exit 48 (ash+applet elencati in matrice), Lua 5.4.8 exit 51, SQLite 3.50.4 exit 52 + persistenza | coreutils complete NO, Python NOT TESTED, BusyBox non installato dall'installer, applet rete/init/vi/tar/touch NOT TESTED, SQLite WAL NO |
| M16 ABI/IPC + processi | IMPLEMENTATO+TESTATO (subset) | musl-epoll 48, musl-unix 49 (stage G audit: identity/perms), musl-inet 50; epoll/eventfd/timerfd/signalfd/select/pselect veri; musl-jobctl 54 (146 check): pgid/sid+setpgid/setsid regole Linux, stop/cont vero WUNTRACED/WCONTINUED, kill/wait per gruppo, waitid P_PGID, tty fg TIOCGPGRP/TIOCSPGRP+SIGTTIN/SIGTTOU, MAP_SHARED file page-cache+msync/writeback, shm_open POSIX, futex/mutex process-shared | SCM_RIGHTS solo memfd verso Wayland (generico EINVAL), pool 32 oggetti, dgram <=1024 B, ring 4 KiB, epoll 32 entry; job control senza termios/TOSTOP/controlling-tty per sessione/SIGHUP gruppo orfano, WNOWAIT EINVAL; MAP_SHARED anon/FIXED ENOSYS, solo file regolari max 4MiB/8 mapping, munmap shared whole-mapping, oltre EOF zeri non SIGBUS, read/write incoerenti fino a writeback, shm /tmp/.shm-* persiste a reboot e /dev/shm non listabile |
| M17 networking/TLS | IMPLEMENTATO+TESTATO (QEMU, peer harness) | musl-net exit 53: TCP/UDP esterni persistenti vs peer 10.0.2.2/10.0.2.3, DNS getaddrinfo UDP, refused/RST/timeout/opzioni; musl-tls exit 54: TLS 1.3 Mbed TLS 3.6.2, verifica catena+hostname, wrong-host rifiutato | Internet reale/slirp egress NOT TESTED, listen esterno EOPNOTSUPP, dgram esterno <=1472B senza frammentazione, ring 4 KiB, niente probe keepalive |
| M18 musl CLI | PARZIALE+TESTATO (app nominate) | BusyBox ash/applet, Lua, SQLite CLI --version | nessuna suite coreutils nominata oltre BusyBox, shell POSIX di sistema assente (ash solo via BusyBox di prova), locale/keymap assenti |
| M19 glibc | PARZIALE+TESTATO (app nominate) | glibc-hello/fileio/pthread exit 51-53 via ld-linux reale, sed/grep di sistema non modificati exit 0 | statfs/sigaltstack/sendfile ENOSYS con fallback, niente ld.so.cache/NSS/locale archive, dlopen moduli glibc NOT TESTED, nessuna claim generica |
| M20 Wayland | PARZIALE+TESTATO (subset) | host 31 check, musl-wayland exit 39: finestra vera, configure/ack, frame/release, input evdev, screendump pattern | libwayland/client terzi NOT TESTED, niente wl_output/keymap/dmabuf/popup/subsurface/clipboard, una finestra/client, resize WM provato solo host-side |

Oltre M20 (GTK/Qt/D-Bus/Mesa/Firefox, hardware reale, xHCI/HDA,
journaling, chiavi produzione, login): PIANIFICATO/NOT TESTED,
nessuna claim. Numerazione: M15-M20 sopra e' quella coerente
con la missione Linux-first in coda; i track swarm (D IPC,
E app, C glibc, F Wayland) sono i veicoli, non milestone.

\1
Prossimo gap oltre M17: coreutils musl nominate una a una,
/proc/self/exe+fd se serve a ldso/BusyBox, getdents oltre 64
entry, fd oltre 32 se BusyBox lo richiede, MAP_SHARED anonimo
se process-shared richiesto. Internet reale/slirp egress
NOT TESTED (M17 provato vs peer harness).
