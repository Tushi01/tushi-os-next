# Development status

Checkpoint M14 Userspace (2026-12-25), branch
`feat/swarm-m14-userspace` da M13 `fee81f5`, commit locali,
niente push/PR senza Tushi.

## Stato

- M12 mergiata (PR #2, remoto main `6ca22ff`, CI push+PR verde,
  host 949, boot 159/0/0).
- M13: musl reale statica (8 app nominate exit 31-38) e
  dinamica via ld-musl (4 app 41-44 + static-PIE 45 + interp
  load_min 47, libreria
  propria, dlopen, TLS), PT_INTERP generalizzato con negativi
  provati, MAP_FIXED/NOREPLACE, CLONE_FILES condivisa, clone
  posix_spawn, prlimit set, affinity/robust/membarrier/rseq/
  clone3 onesti, alarm/setitimer, auxv completa. Dettaglio:
  LINUX_COMPATIBILITY_STATUS.md, matrice app in
  LINUX_APPLICATION_MATRIX.md, glibc solo audit.
- M13 baseline: host 969 PASS, boot 162/0/0.
- M14: FHS completo (mkimage/installer/seed kernel), /dev
  null/zero/full/random/urandom/tty seriale, /proc reale
  (self/cmdline/stat/status/meminfo/cpuinfo/uptime/version/
  mounts), symlink veri TushiFS+VFS (ELOOP/NOFOLLOW/lstat),
  sticky /tmp, app musl-userspace exit 46 in /usr/bin.
  Dettaglio: LINUX_COMPATIBILITY_STATUS.md.
- Baseline M14 su main (fuzz+Lua/SQLite+BusyBox+IPC):
  host 996 PASS (979+17), boot 166/0/0 (165+1 check
  musl-userspace), 16 suite host.
- Wayland track F integrato sopra M14: server wl_* nel desktop
  nativo, client musl-wayland exit 39 su AF_UNIX generico
  `/run/user/1000/wayland-0` (/run+/run/user nello skeleton
  FHS, 1000 0700 creato dal kernel), memfd+SCM_RIGHTS.
  Baseline union: host 1026 PASS (996+30), boot 168/0/0
  (166+2), 17 suite host. Dettaglio: docs/WAYLAND.md.
  CI installa musl-tools in tutti i job; assenza toolchain =
  failure rumoroso, mai skip. Nessun blob musl nel repo.

## Prossimo gap: M15 Ecosystem

BusyBox musl statico e' gia' app nominata (main); coreutils
musl nominate una a una, /proc/self/exe+fd
se serve a ldso/BusyBox, getdents oltre 64 entry, fd oltre
32 se BusyBox lo richiede, MAP_SHARED anonimo se
process-shared richiesto, socket Linux solo se prioritizzato.
Prerequisiti M14 chiusi: FHS, /dev, /proc, symlink, sticky.
