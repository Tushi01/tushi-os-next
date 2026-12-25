# ADR-010 — Modello uid/gid + capability

Stato: accettata e implementata (M11 fase 3, 2026-12-25).

## Contesto

Audit M11 F1/F5: tutti i processi giravano uid 0, quindi le
syscall privilegiate (raw disk, installer/updater) erano
raggiungibili da qualunque app, e il framebuffer si claimava per
nome processo (`desktop`), falsificabile da chiunque.

## Decisione

- Ogni processo porta **uid, gid e maschera di capability**
  (`kernel/cred.h`, logica pura host-testata).
- **Sessione utente di default uid/gid 1000** (utente tushi):
  desktop, shell e ogni app spawnata. Niente login/password per
  ora: e' la sessione di default, non autenticazione (dichiarato).
- **Root solo servizi dichiarati**: `serviced` (uid 0, CAP_DISK),
  broker IPC che esegue installer/updater solo su richieste
  allowlistate della sessione leader spawnata da init
  (`admin installer|updater ...` dalla shell). `updater confirm`
  root spawnato dal kernel per il trial boot (ADR-011).
- **Capability** concesse esplicitamente allo spawn da init/root:
  `CAP_DISPLAY` (fb claim + input + shm_map_for, solo desktop),
  `CAP_DISK` (raw disk), `CAP_NET_RAW` (ICMP ping). Spawn ordinario
  eredita uid/gid con **caps=0**: le capability non si ereditano e
  un genitore non-root non puo' delegarle (`SPAWN_EX` con
  credenziali diverse o capability da non-root = EPERM). Il FB
  claim non guarda piu' il nome processo.
- **setuid/setgid root-only**; il drop da root a non-root azzera
  le capability ed e' irreversibile.
- **Permessi file owner/group/other enforced** per processi reali
  (inode TushiFS con owner_uid + owner_gid; immagini vecchie
  leggono gid 0). `/home` appartiene a 1000:1000, `/etc` e' root.

## Conseguenze

Un'app compromessa gira uid 1000 senza capability: non legge
`/etc/secret` 0600, non scrive fuori home, raw disk/FB/input/ping
= EPERM, setuid(0) negato. Prove permanenti: `permtest`
(SECURITY-USER-OK) a ogni boot live, shell installata uid 1000
negata su /etc/installer/FB nel boot test, host test credenziali
in `tests/host/test_security.c`.

Limiti dichiarati: niente login/password/sudo con password
(serviced accetta la sessione leader, non autentica una persona),
niente ACL, niente gruppi multipli per processo, niente
namespaces/seccomp.
