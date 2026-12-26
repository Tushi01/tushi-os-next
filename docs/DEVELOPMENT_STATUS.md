# Development status

Checkpoint integrazione track C glibc su main M14
(2026-12-26), branch `feat/swarm-glibc` ribasato su main
`435cef1`, commit locali, niente push/PR senza Tushi.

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
  LINUX_APPLICATION_MATRIX.md. SWARM track C glibc:
  ld-linux/libc.so.6 reali, app nominate 51-53 + sed/grep
  di sistema non modificati exit 0 (LINUX_RUNTIME.md).
- M13 baseline: host 969 PASS, boot 162/0/0.
- M14: FHS completo (mkimage/installer/seed kernel), /dev
  null/zero/full/random/urandom/tty seriale, /proc reale
  (self/cmdline/stat/status/meminfo/cpuinfo/uptime/version/
  mounts), symlink veri TushiFS+VFS (ELOOP/NOFOLLOW/lstat),
  sticky /tmp, app musl-userspace exit 46 in /usr/bin.
  Dettaglio: LINUX_COMPATIBILITY_STATUS.md.
- Baseline integrate su main (fuzz+Lua/SQLite+BusyBox+IPC+M14)
  + track C glibc: host 996 PASS, boot 168/0/0 (166+2 check
  glibc), 16 suite host.
- Wayland track F integrato sopra main (M14+glibc): server wl_*
  nel desktop nativo, client musl-wayland exit 39 su AF_UNIX
  generico `/run/user/1000/wayland-0` (/run+/run/user nello
  skeleton FHS, 1000 0700 creato dal kernel), memfd+SCM_RIGHTS.
  Baseline union finale: host 1026 PASS (996+30), boot 170/0/0
  (168+2), 17 suite host. Dettaglio: docs/WAYLAND.md.
  CI installa musl-tools + pacchetti host glibc (libc6/sed/
  grep/libpcre2-8-0/libacl1/libselinux1) in tutti i job;
  assenza toolchain/file host = failure rumoroso, mai skip.
  Nessun blob musl/glibc nel repo.

## Prossimo gap: M15 Ecosystem

BusyBox musl statico e' gia' app nominata (main); coreutils
musl nominate una a una, /proc/self/exe+fd
se serve a ldso/BusyBox, getdents oltre 64 entry, fd oltre
32 se BusyBox lo richiede, MAP_SHARED anonimo se
process-shared richiesto, TCP esterno/slirp socket NOT TESTED.
Prerequisiti M14 chiusi: FHS, /dev, /proc, symlink, sticky.
