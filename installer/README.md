# installer/

Stato: **IMPLEMENTATO + TESTATO** in QEMU (M10). Il codice non vive in
questa directory: installer e updater ring 3 in `apps/installer.c` e
`apps/updater.c`, formato pacchetto update in `kernel/update_pkg.h`,
immagine GPT da `scripts/make-gpt.py`, slot A/B nel bootloader
(`boot/boot.c`). Limiti onesti: update HMAC (non firma asimmetrica),
niente trial-boot counter, hardware reale NOT TESTED.
Dettagli: `docs/RELEASE-NOTES-0.1.0-rc1.md`, `docs/M11-AUDIT.md`.

SWARM3 track D: il sistema installato include l'userspace
Linux vero del live (BusyBox 1.37.0 + link applet in /bin,
GNU make/tar/gzip, curl HTTP-only, Lua, SQLite CLI, sed/grep
glibc, ld-musl/libc.so, ld-linux + libc.so.6/libpcre2/
libacl/libselinux, /etc//proc//dev). Preflight: payload
totale e cap per-file TushiFS verificati contro la root
(cap 240 MiB) prima di scrivere la GPT; disco insufficiente
= rifiuto senza cancellare. Diagnostico spedito:
`/etc/installed-linux-check.sh` (busybox sh, uid 1000),
eseguito dal boot test dopo reboot dal solo disco
installato, marker INSTALLED-LINUX-OK + exit 0. Non
installati, dichiarato: python3 e zip/unzip (assenti dal
live), fixture di test live-only. Solo dischi virtuali
QEMU; hardware reale NOT TESTED.
