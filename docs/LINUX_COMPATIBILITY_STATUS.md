# Linux compatibility status

Audit M12 (Linux-first) su main M11 `1479350`, 2026-12-25.
Dettaglio syscall: `docs/LINUX_SYSCALL_STATUS.md`. Runtime:
`docs/LINUX_RUNTIME.md`. App nominate: `docs/LINUX_APPLICATION_MATRIX.md`.

## Architettura verificata (codice, non doc)

- Personality per-task (`kernel/sched.h`): ELF senza nota Tushi =
  Linux, dispatch in `kernel/syscall.c:linux_dispatch`, errno Linux
  negati, default `-ENOSYS`. Puntatori utente validati pagina per
  pagina (`copy_from/to_user`, `user_range_writable`).
- Loader ELF64 (`exec/elf64.c` parser puro host-testato,
  `kernel/process.c:load_elf_image/process_spawn`): ET_EXEC/ET_DYN,
  bias per PIE senza interp rifiutato se PT_DYNAMIC (static-PIE
  ENOEXEC), PT_INTERP solo `/lib/ld-tushi.so.1` (nostro), interp
  straniero ENOEXEC onesto. Stack SysV argc/argv/envp(default
  fisso)/auxv. **execve assente (ENOSYS)**: spawn crea sempre un
  nuovo task da kernel/shell; nessun replace-image.
- Processi (`kernel/process.c`, `kernel/sched.c`, `kernel/compat.c`):
  fork eager-copy (niente COW), clone thread con address space
  condiviso e fd table copiata (CLONE_FILES ENOSYS), exit/exit_group,
  wait4 con stato segnale, zombie/reap, orfani a init, clear_tid +
  futex wake (join pthread-style), FS TLS per thread.
- Segnali (`kernel/compat.c`): disposizioni per-processo, maschera
  e pending per-thread, frame con siginfo+ucontext (RIP
  modificabile), restorer kernel, delivery a ritorno syscall /
  eccezione / tick. Niente SA_RESTART reale (EINTR), niente job
  control (stop senza handler ENOSYS), SIGKILL/STOP non bloccabili.
- Memoria: mmap anonimo + file-backed MAP_PRIVATE (copia, niente
  write-back), MAP_SHARED/FIXED ENOSYS, munmap solo arena mmap
  (parziale ok), mprotect reale W^X, brk con crescita/shrink.
  Niente VMA tracking: madvise/mremap assenti, munmap di segmenti
  ELF/stack fuori arena rifiutato EINVAL dichiarato.
- FS (`fs/vfs.c` su `fs/tushifs.c`): path assoluti (max 127 char),
  permessi uid/gid + execute sugli antenati, open-file refcounted
  con offset condiviso dup/fork, identita' inode+generation sugli
  fd (unlink+recreate non redirige un fd aperto). **cwd non esiste**
  (getcwd sempre `/`, chdir altre dir ENOSYS), **dirfd reali
  assenti** (solo AT_FDCWD), niente symlink/hardlink/rename,
  niente /proc /dev. ftruncate/fsync/umask/statx/readlink assenti.
  Bug audit: faccessat non verifica il mode; pwrite64 muove
  l'offset (dichiarato); getdents64 cap 64 entry dichiarato.
- Pipe/fd (`kernel/compat.c`): slot 0-31 console/pipe/file, pipe
  8 KiB bloccanti/nonbloccanti, EOF/EPIPE+SIGPIPE, poll/ppoll,
  dup/dup2/dup3, fcntl base, O_CLOEXEC tracciato ma **mai
  applicato** (execve assente).

## Gap M12 (in ordine)

1. Regressione CI shell session (run 51831626310) — fix test
   deterministico, assert invariati.
2. execve vera con rollback, argv/envp/auxv, PT_INTERP, CLOEXEC,
   reset handler (SIG_IGN preservato), maschera preservata.
3. cwd per-processo + dirfd reali (openat/mkdirat/unlinkat/
   newfstatat/faccessat/renameat), path relativi veri.
4. rename, ftruncate/truncate, fsync/fdatasync, umask+mode,
   statx, readlink (EINVAL: niente symlink), waitid, prctl minimo,
   arch_prctl GS, getgroups.
5. madvise (DONTNEED reale su anonimo), mremap; MAP_SHARED resta
   ENOSYS dichiarato finche' non c'e' tracking condiviso onesto.
6. Test: app Linux nominata nuova (exec/fs/mem/thread) in boot
   test + host test per logica pura (path, rename TushiFS).

## Non-obiettivi M12

musl/glibc (M13), socket Linux, /proc-/dev completi, job control,
process group, COW, MAP_SHARED, symlink (TushiFS non li supporta:
errno onesto, niente fake).
