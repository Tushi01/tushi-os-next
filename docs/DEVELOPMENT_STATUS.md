# Development status

Checkpoint M12 Linux Foundation (2026-12-25), branch
`feat/m12-linux-foundation` da main M11 `1479350`. Niente push/PR
senza Tushi.

## Baseline M11 verificata

- Host 857 PASS / 0 FAIL (15 suite), boot locale 158/0/0.
- CI post-merge main run 51831626310: boot FAIL, PASS=156 FAIL=2
  (interactive shell, m11 desktop survives crashing client),
  stessa sessione run_qemu_shell. Diagnosi e fix: vedi commit
  test shell + LINUX_COMPATIBILITY_STATUS.md.

## M12 in corso

Audit scritto prima del codice (5 doc Linux). Target: execve,
cwd/dirfd, rename/ftruncate/fsync/umask/statx/readlink/waitid/
prctl, madvise/mremap, app di test Linux nominata nuova, baseline
CI aggiornata senza cali.

## Prossimo gap dopo M12

M13 Runtime: musl statica e dinamica vera (interp musl), poi
glibc audit. Prima servono execve+cwd+syscall FS di M12.
