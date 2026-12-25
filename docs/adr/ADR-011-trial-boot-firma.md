# ADR-011 — Trial boot A/B e firma Ed25519 update/kernel

Stato: accettata e implementata (M11 fase 3, 2026-12-25).

## Contesto

Audit M11 F2/F3: update autenticato HMAC a chiave condivisa
shippata sul device (chi legge il disco forgia pacchetti), slot B
committato all'apply senza prova di boot (kernel B rotto = sistema
rotto finche' qualcuno non fa rollback a mano), kernel su ESP
sostituibile anche con Secure Boot attivo.

## Decisione

- **Ed25519 (RFC 8032) scritto da noi** (`crypto/ed25519.c`,
  SHA-512 nostro FIPS 180-4): solo verifica nel sistema, firma
  lato host in `tools/update_pkg.py`. Equazione cofactorless,
  `S < L`, punti small-order rifiutati, decode canonico.
- **Pacchetto update v2** (header 256 B): firma Ed25519 su
  dominio `TUSHI-UPDATE-V2` + header + payload, piu' firma
  detached del kernel (`TUSHI-KERNEL-V1`) che l'updater scrive
  come `KERNELB.SIG`. Key id deve combaciare con la chiave
  incorporata. **HMAC v1 rifiutato esplicitamente**
  (`UPDATE-REJECTED legacy-hmac`), nessuna chiave privata o
  simmetrica sul device.
- **Bootloader verifica la firma detached di ogni slot**
  (`KERNEL.SIG`/`KERNELB.SIG`) prima di saltare: kernel non
  firmato/manomesso = slot rifiutato, recovery all'altro slot.
  Secure Boot autentica il bootloader, questa firma autentica il
  kernel: insieme chiudono la catena fino al kernel.
- **Trial boot**: `TUSHI.CFG` = slot committato, `TRIAL.CFG` su
  ESP = slot non confermato (`trial=b`, `tries=N`, `version=V`).
  L'apply scrive slot B + sig e per ultimo `TRIAL.CFG`; slot
  committato e versione installata NON cambiano. Il bootloader
  incrementa `tries` e lo persiste **prima** del jump; il kernel
  spawna `updater confirm` root solo dopo che il desktop possiede
  il framebuffer (init+desktop raggiunti): confirm flippa lo slot
  committato, cancella il trial, committa la versione
  (`BOOT-CONFIRMED`). Dopo **3 tentativi non confermati** il
  bootloader cancella il trial e torna allo slot committato
  (`TRIAL-ROLLBACK`).
- **Chiave test dichiarata**: `tushi-test-key-1`, seed pubblicato
  00..1f, pubblica in `crypto/update_key.h`. Prova il meccanismo,
  non autentica produzione. Provisioning produzione in
  `docs/SECURITY.md` (seed offline, mai nel repo/device).

## Conseguenze

Update corrotto/chiave sbagliata/HMAC-only rifiutati prima di
scrivere; kernel B che panica torna da solo ad A dopo 3 boot;
versione committata solo a boot B confermato. Prove permanenti
nel boot test M10/M11 e host test `test_security.c` (vettore
RFC 8032 + negativi).

Limiti dichiarati: rotazione chiave richiede rebuild
updater+bootloader (nessun keyring multi-chiave), verifica
Ed25519 non constant-time (input pubblici, mai per firma/segreti),
Secure Boot su hardware reale NOT TESTED (provato in OVMF con
chiavi test snakeoil).
