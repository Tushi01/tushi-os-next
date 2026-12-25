# Linux application matrix

Solo app nominate effettivamente eseguite in QEMU (self-test M6,
exit code assertiti, leak frame esatto). Nessuna claim generica
"compatibile Linux". Toolchain musl: musl-gcc (musl-tools
1.2.4, Ubuntu 24.04), sorgenti in `tests/compat/linux/musl/`,
build da Makefile. glibc: NOT TESTED (solo audit in
LINUX_RUNTIME.md).

## App nostdlib (M6-M12)

| App | Tipo | Prova | Exit |
|---|---|---|---|
| linux-hello (`/bin/linux-hello`) | ELF64 statico nostdlib, syscall grezze | LINUX-HELLO/AUXV/FILE/BRK/MMAPP/ENOSYS/APP-OK | 7 |
| linux-posix (`/bin/linux-posix`) | ELF64 statico nostdlib | SIGNAL/PIPE/SIGPIPE/FORK/SIGSEGV/EINTR/CLONE-FUTEX/DIRENT-MPROTECT/POSIX-APP-OK | 11 |
| linux-dynamic (`/bin/linux-dynamic`) | ET_DYN PT_INTERP=/lib/ld-tushi.so.1, DT_NEEDED libtushilinux.so.1 (nostra) | LD-TUSHI-OK, LINUX-DYNAMIC-OK | 12 |
| linux-m12 (`/bin/linux-m12`) | ELF64 statico nostdlib, M12 | M12-*/APP-OK, check numerati | 13 |

## App musl statiche (M13, musl-gcc -static)

| App | Superficie esercitata | Marker | Exit |
|---|---|---|---|
| musl-hello | printf/puts/snprintf, getenv, getauxval (PAGESZ/SECURE), getuid, dlopen statico rifiutato onesto | MUSL-HELLO-OK | 31 |
| musl-fileio | mkdir/fopen/fprintf/fgets/fseek/fstat/stat/access/opendir/readdir/rename/chdir/getcwd/fread/unlink/rmdir, ENOENT | MUSL-FILEIO-OK | 32 |
| musl-stress | malloc/calloc/realloc/free (128 alloc pattern-verificate, 1-2 MiB), qsort, snprintf/sscanf %f | MUSL-STRESS-OK | 33 |
| musl-time-signal | clock_gettime mono/realtime, gettimeofday, clock_getres, nanosleep, clock_nanosleep ABSTIME, sigaction+raise, sigprocmask/sigpending, setitimer SIGALRM | MUSL-TIME-SIGNAL-OK | 34 |
| musl-proc | fork+waitpid, fork+execve musl-hello, pipe+dup2, posix_spawn, execve ENOENT | MUSL-PROC-OK | 35 |
| musl-pthread | 4 thread mutex contatore esatto 40000, condvar, __thread, join, fd aperto in thread letto da main (CLONE_FILES) | MUSL-PTHREAD-OK | 36 |
| musl-syscall | sched_getaffinity CPU0, membarrier QUERY/EINVAL, rseq/clone3 ENOSYS, robust list set/get+EINVAL, MAP_FIXED/NOREPLACE EEXIST, MAP_SHARED ENOSYS, MADV_FREE, prlimit NOFILE+EMFILE+EINVAL/EPERM, getcpu | MUSL-SYSCALL-OK | 37 |
| musl-review | regressioni review M13: churn fd 4 thread (slot unici, contenuto esatto) + fork durante churn + leak round tabella piena x2, dup refcount, O_NOCTTY, NOFILE dup2/dup3 EBADF + F_DUPFD EINVAL, AS mremap/brk, MAP_FIXED alto + plain mmap, readv/writev esatti, getcpu tcache EINVAL, affinity mask/size EINVAL, clock COARSE/BOOTTIME, getitimer/alarm valori veri + tv negativo EINVAL, nanosleep overflow EINTR, itimer fork disarmato + alarm/robust non sopravvivono execve, get_robust_list altro task, clone SETTID bad ptr EFAULT senza figlio | MUSL-REVIEW-OK (+MUSL-REVIEW-EXEC-OK) | 38 |

## App musl dinamiche (M13, ld-musl reale in /lib)

| App | Tipo/librerie | Prova | Exit |
|---|---|---|---|
| musl-dyn-hello | PIE, PT_INTERP /lib/ld-musl-x86_64.so.1, DT_NEEDED libc.so | MUSL-DYN-HELLO-OK | 41 |
| musl-dyn-lib | + DT_NEEDED libmusltest.so (RUNPATH /lib), ctor/dtor exe+.so, dato/funzione via PLT/GOT, __thread in .so | MUSL-LIB-CTOR/EXE-CTOR/DYN-LIB/LIB-DTOR-OK | 42 |
| musl-dlopen | dlopen/dlsym/dlclose /lib/libmusltest.so, dlopen mancante NULL+dlerror | MUSL-DLOPEN-OK | 43 |
| musl-dyn-tls | __thread in exe e .so, main+thread valori distinti | MUSL-DYN-TLS-OK | 44 |
| musl-static-pie | musl -static-pie, PT_DYNAMIC senza interp, self-reloc | MUSL-STATIC-PIE-OK | 45 |
| musl-dyn-loadmin | PT_INTERP /lib/interp-loadmin.so.1 (fixture nostdlib, PT_LOAD da vaddr 0x20000): AT_BASE == load bias 0x30000000 | INTERP-LOADMIN-OK | 47 |

## Negativi PT_INTERP (M13, spawn deve fallire)

| Fixture | PT_INTERP | Errno atteso |
|---|---|---|
| musl-badinterp-foreign | /lib/ld-linux-x86-64.so.2 (assente) | ENOENT |
| musl-badinterp-malformed | /bin/bad-elf (troncato) | ENOEXEC |
| musl-badinterp-nonexec | /etc/motd (0644) | EACCES |
| musl-badinterp-relative | lib/ld.so | ENOEXEC |
| musl-badinterp-etexec | /bin/musl-hello (ET_EXEC) | ENOEXEC |
| musl-badinterp-selfinterp | /bin/musl-dyn-hello (ha PT_INTERP) | ENOEXEC |

## App terze grandi musl statiche (swarm track E)

Sorgenti ufficiali pinnate + checksum, fetch riproducibile
`tests/linux-compat/apps/fetch.sh` in `build/apps-src/`
(niente sorgenti committati; download bloccato = build
fallisce rumorosamente, cache verificata = niente rete;
fallback dichiarato non automatico: `apt-get source` con
re-pin). Toolchain: musl-gcc (musl-tools 1.2.4) `-O2 -s
-static`. Licenze/provenienza: THIRD-PARTY.md.

| App | Versione/licenza | Prova | Exit |
|---|---|---|---|
| lua (`/bin/lua`, 350128 B) | Lua 5.4.8, MIT, `-DLUA_USE_POSIX` (no readline, no dlopen) | interprete vero esegue `/usr/share/lua/selftest.lua`: string (format/match/gsub/rep), table sort/concat/pack, math/libm, closure/metatable/coroutine/pcall, utf8, io su TushiFS (write/seek/read/lines/remove), os getenv/time/date/clock; LUA-APP-OK | 51 |
| sqlite3 CLI (`/bin/sqlite3`, 1419024 B) | SQLite 3.50.4, public domain, amalgamation + shell.c, THREADSAFE=1, OMIT_LOAD_EXTENSION, ENABLE_MATH_FUNCTIONS | `--version` stampa 3.50.4 (CLI interattiva/SQL da stdin NOT TESTED: spawn kernel passa un solo arg) | 0 |
| sqlite-test (`/bin/sqlite-test`, 1083184 B) | SQLite 3.50.4 amalgamation + harness nostro | DB su TushiFS `$HOME/sqlite-selftest.db`: CREATE/INSERT 100 righe in transazione/bind, SELECT aggregati esatti, integrity_check=ok, lock esclusivo vs contender forkato = SQLITE_BUSY (fcntl F_SETLK veri), close/reopen; boot successivi stesso disco: SQLITE-PERSIST-OK (conteggi verificati, boot incrementato); SQLITE-APP-OK | 52 |

Fix syscall guidato: fcntl F_GETLK/F_SETLK/F_SETLKW erano
ENOSYS e SQLite non apriva nessun DB; ora lock POSIX
byte-range veri in `kernel/syscall.c` (semplificazioni
dichiarate: reap lazy a owner morto invece di release a
close, niente split di range, niente deadlock detection,
alias su inode riusato). Limitazioni app: Lua
`package.loadlib`/C modules assenti (no dlopen statico),
`os.execute`/`io.popen` NOT TESTED (shell nativa non
POSIX); SQLite WAL NOT TESTED (richiede mmap SHARED/shm,
journal DELETE+synchronous FULL provati), estensioni
loadable omesse a compile-time. Python: NOT TESTED, non
tentato (stretch condizionato a chiusura rapida; il lavoro
lock fcntl lo ha escluso).

Limitazioni per app: vedi limiti dichiarati in
LINUX_RUNTIME.md (MAP_SHARED, robust owner-death, /proc,
socket, glibc NOT TESTED). Superficie syscall esercitata:
tabella in LINUX_SYSCALL_STATUS.md (colonna Test).
