# installer/

Stato: **IMPLEMENTATO + TESTATO** in QEMU (M10). Il codice non vive in
questa directory: installer e updater ring 3 in `apps/installer.c` e
`apps/updater.c`, formato pacchetto update in `kernel/update_pkg.h`,
immagine GPT da `scripts/make-gpt.py`, slot A/B nel bootloader
(`boot/boot.c`). Limiti onesti: update HMAC (non firma asimmetrica),
niente trial-boot counter, hardware reale NOT TESTED.
Dettagli: `docs/RELEASE-NOTES-0.1.0-rc1.md`, `docs/M11-AUDIT.md`.
