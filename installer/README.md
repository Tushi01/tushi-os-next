# installer/

Stato: **IMPLEMENTATO + TESTATO** in QEMU (M10). Il codice non vive in
questa directory: installer e updater ring 3 in `apps/installer.c` e
`apps/updater.c`, formato pacchetto update in `kernel/update_pkg.h`,
immagine GPT da `scripts/make-gpt.py`, slot A/B nel bootloader
(`boot/boot.c`). Update firmati Ed25519 (detached, chiavi TEST
pubblicate; produzione = decisione utente, NOT TESTED) con
trial boot: contatore tentativi in `\trial.cfg`, rollback
automatico allo slot committato dopo 3 boot non confermati
(M11, ADR-011). Limiti onesti: installer provato solo su dischi
virtuali QEMU, installazione su hardware reale NOT TESTED.
Dettagli: `docs/RELEASE-NOTES-0.1.0-rc1.md`, `docs/M11-AUDIT.md`.

SWARM3 track D (integrato su base python/git/cairo/
curl-https): il sistema installato include l'userspace
Linux vero del live (BusyBox 1.37.0 + link applet in /bin
incl. touch/sleep, GNU make/tar/gzip, curl HTTPS + bundle
CA Mozilla, Lua, SQLite CLI, CPython 3.12 + python312.zip,
git 2.47.1, cairo-test + font DejaVu + fonts.conf, tool
glibc sed/grep+glibc2, ld-musl/libc.so, ld-linux +
libc.so.6/libpcre2/libacl/libselinux/libattr/libm/
libnss_files/libgcc_s + locale C.utf8, /etc//proc//dev).
Preflight: payload totale e cap per-file TushiFS verificati
contro la root (cap 240 MiB) prima di scrivere la GPT;
disco insufficiente = rifiuto senza cancellare. Diagnostico
spedito: `/etc/installed-linux-check.sh` (busybox sh,
uid 1000), eseguito dal boot test dopo reboot dal solo
disco installato, marker INSTALLED-LINUX-OK + exit 0
(sotto-marker PYTHON/GIT/CAIRO/CA-BUNDLE/CURL-HTTPS/TOUCH).
Non installati, dichiarato: binari zip/unzip (assenti dal
live), cert CA di test M17 (fixture, mai spedito), fixture
di test live-only. Solo dischi virtuali QEMU; hardware
reale NOT TESTED.
