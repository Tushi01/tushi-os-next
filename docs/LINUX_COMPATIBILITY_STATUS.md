# Linux compatibility status

M12 Linux Foundation chiusa su branch `feat/m12-linux-foundation`
(2026-12-25), da main M11 `1479350`. Dettaglio syscall:
`docs/LINUX_SYSCALL_STATUS.md`. Runtime: `docs/LINUX_RUNTIME.md`.
App nominate: `docs/LINUX_APPLICATION_MATRIX.md`.

## Fatto in M12 (provato da linux-m12, exit 13, in boot test)

- **Regressione CI** run 51831626310 (boot 156/2, sessione shell):
  driver marker/event-driven con nudge su idle, F2 reinviato fino
  a THEME-LIGHT, exit reinviato se perso, timeout 180 s. Assert
  invariati. Sessione riprodotta in locale 2/2 (~14 s).
- **execve vera**: nuova immagine caricata a parte e commit solo
  a successo (rollback totale su ENOENT/ENOEXEC/EACCES/EFAULT),
  stesso pid/tgid, argv/envp/auxv del chiamante, PT_INTERP
  ld-tushi, fd ereditati meno FD_CLOEXEC (offset condiviso),
  cwd/umask/uid/gid/caps e maschera+pending preservati, handler
  catturati reset a SIG_DFL, SIG_IGN mantenuto, de-exec dei
  thread fratelli dopo il load (reap zombie incluso). Exec da
  non-leader e con fb/shm: ENOSYS dichiarato. Nessun setuid bit
  in TushiFS: nessuna escalation possibile.
- **cwd per-processo + dirfd reali**: path relativi, `.`/`..`
  normalizzati (clamp root), openat/mkdirat/unlinkat/newfstatat/
  faccessat/renameat/fchmodat/readlinkat/statx su dirfd veri,
  AT_EMPTY_PATH, getcwd/chdir/fchdir con permessi.
- **FS**: rename/renameat/renameat2 (replace file/dir vuota,
  subtree EINVAL, dirent nuovo prima del vecchio), truncate/
  ftruncate, fsync/fdatasync (flush device), umask+mode di
  creazione, statx (mask senza timestamp: TushiFS non li ha),
  readlink EINVAL (niente symlink), link/symlink EPERM onesto,
  chmod/fchmod/fchmodat, chown root-only, faccessat con mode
  verificato (fix audit), pwrite senza muovere l'offset (fix
  dichiarato M11), open O_CREAT mode 0 riesce come Linux.
- **Processi/segnali/thread**: waitid con siginfo, prctl
  (name/dumpable/no_new_privs), arch_prctl GS, getgroups,
  prlimit64 get reale (set ENOSYS), SIGINT/TERM/ABRT/CHLD con
  handler, rt_sigsuspend, 4 thread futex mutex+barrier con
  contatore esatto 20000 e join clear_tid.
- **Memoria**: madvise DONTNEED reale su arena anonima, mremap
  shrink/grow MAYMOVE con copia, munmap parziale provato con
  SIGSEGV sul buco. MAP_SHARED/MAP_FIXED restano ENOSYS
  dichiarati (niente tracking condiviso onesto ancora).

## Limiti dichiarati (non fake)

musl/glibc NOT TESTED (M13); socket Linux ENOSYS; niente
/proc /dev, symlink/hardlink, job control/process group
(kill pid<=0 ENOSYS, waitid P_PGID ENOSYS, WSTOPPED EINVAL),
SA_RESTART (EINTR), COW (fork eager), MAP_SHARED, timestamp
(utimensat ENOSYS), gruppi supplementari, euid separato,
getrandom non crittografico, fd max 32, path max 127, execve
argv/envp max 32+32 stringhe / 8 KiB totali, CLONE_FS non
condivide cwd tra thread (copia alla clone), ioctl termios
TCGETS = ENOTTY (isatty falso sulla seriale), fd aperto su file
unlinkato: identity check EBADF (Linux continuerebbe a leggere;
rename invece aggiorna fd aperti e cwd).
