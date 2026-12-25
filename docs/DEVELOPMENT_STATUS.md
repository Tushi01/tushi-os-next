# Development status

Checkpoint M12 Linux Foundation (2026-12-25), branch
`feat/m12-linux-foundation` da main M11 `1479350`, commit locali,
niente push/PR senza Tushi.

## Stato

- M11: host 857, boot locale 158/0/0; CI post-merge run
  51831626310 boot FAIL 156/2 (sessione shell) — causa e fix in
  LINUX_COMPATIBILITY_STATUS.md, assert invariati.
- M12: execve, cwd/dirfd, rename/truncate/fsync/umask/statx/
  readlink/waitid/prctl/madvise/mremap implementati e provati da
  app nominata linux-m12 (exit 13) + host test path/rename.
  Baseline nuove: host 886 PASS, boot 159/0/0 (da confermare a
  fine suite completa, vedi TESTING.md).

## Prossimo gap: M13 Runtime

musl statica vera, poi musl dinamica (interp musl: TLS, auxv
completa, syscall di startup), glibc solo audit. Prerequisiti
M12 chiusi: execve, cwd/dirfd, FS syscall, segnali/thread.
Gap noti verso musl: MAP_SHARED anonimo, set_tid_address/
robust list gia' presenti, prlimit set, clock_gettime vDSO
assente (syscall diretta ok), getrandom ok non crypto.
