# Development status

Checkpoint M13 Linux Runtime (2026-12-25), branch
`feat/m13-linux-runtime` da main M12 `4a2cd0f`, commit locali,
niente push/PR senza Tushi.

## Stato

- M12 mergiata (PR #2, remoto main `6ca22ff`, CI push+PR verde,
  host 949, boot 159/0/0).
- M13: musl reale statica (7 app nominate exit 31-37) e
  dinamica via ld-musl (4 app 41-44 + static-PIE 45, libreria
  propria, dlopen, TLS), PT_INTERP generalizzato con negativi
  provati, MAP_FIXED/NOREPLACE, CLONE_FILES condivisa, clone
  posix_spawn, prlimit set, affinity/robust/membarrier/rseq/
  clone3 onesti, alarm/setitimer, auxv completa. Dettaglio:
  LINUX_COMPATIBILITY_STATUS.md, matrice app in
  LINUX_APPLICATION_MATRIX.md, glibc solo audit.
- Baseline nuove: host 963 PASS, boot 162/0/0 (da confermare a
  fine suite completa `make clean && make test`, TESTING.md).
  CI installa musl-tools in tutti i job; assenza toolchain =
  failure rumoroso, mai skip. Nessun blob musl nel repo.

## Prossimo gap: M14 Userspace

FHS layout (/bin /lib /etc /home gia' presenti; mancano /dev
/dev/null/console, /proc minimo self/exe+maps se serve a ldso/
glibc, /tmp), shell POSIX-ish o BusyBox musl statico come app
nominata terza, coreutils musl nominate una a una, getdents
oltre 64 entry, fd oltre 32 se BusyBox lo richiede, MAP_SHARED
anonimo se process-shared richiesto, socket Linux solo se
prioritizzato. Prerequisiti M13 chiusi: runtime musl completo
statico/dinamico, execve, thread/segnali, FS POSIX.
