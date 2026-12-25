# Linux runtime

Come un binario Linux gira su Tushi OS NEXT (M13: musl vera).

## Riconoscimento e caricamento

ELF64 x86-64 ET_EXEC/ET_DYN senza PT_NOTE Tushi = personality
Linux (`kernel/process.c:load_program_image`). Segmenti PT_LOAD
mappati W^X (W+X mai), bias 0x10000000 per ET_DYN con
load_min < 1 pagina, interp a bias 0x30000000. PT_DYNAMIC senza
interp su ET_DYN = static-PIE self-relocante, gira (musl
`-static-pie` provato); su ET_EXEC = ENOEXEC.

## PT_INTERP generalizzato (M13)

PT_INTERP e' un path VFS come su Linux: ld-tushi nostro, il vero
`/lib/ld-musl-x86_64.so.1`, o qualsiasi altro file interp.
Validazione kernel: forma path (assoluto, niente componenti
vuoti/`.`/`..`, max 63 byte: `elf64_interp_path_ok`, host test),
esistenza (mancante = ENOENT), permesso exec per uid/gid con
ancestors (non eseguibile = EACCES), interp ET_DYN ben formato
senza PT_INTERP proprio e senza nota Tushi (malformato =
ENOEXEC), range interp senza collisione con main image e
finestra brk. Negativi provati in self-test M6: foreign
(ld-linux assente) ENOENT, malformed ENOEXEC, non-exec EACCES,
relativo ENOEXEC, interp ET_EXEC ENOEXEC, interp con PT_INTERP
ENOEXEC. L'interp gira con uid/gid del chiamante e caps azzerate
a exec: puntare PT_INTERP a un file non concede nulla che il
chiamante non potesse execare direttamente. Nessun setuid bit
in TushiFS: AT_SECURE=0 sempre, dichiarato.

## Stack iniziale / auxv

SysV: argc, argv[], NULL, envp[], NULL, auxv, rsp 16-allineato,
stack 8 pagine (32 KiB) con guard implicita. Auxv: AT_PHDR/
PHENT/PHNUM/PAGESZ/ENTRY/UID/EUID/GID/EGID/RANDOM/BASE/EXECFN/
FLAGS=0/HWCAP (CPUID leaf1 EDX vero)/CLKTCK=100/SECURE=0/NULL.
Per le app dinamiche AT_PHDR/AT_ENTRY sono del programma
principale, AT_BASE e' la base reale dell'interp. Env di
default allo spawn kernel: PATH/TERM/HOME/USER fissi; execve usa
argv/envp del chiamante (max 32+32).

## musl reale (M13)

Toolchain host musl-tools 1.2.4 (Debian/Ubuntu), sorgenti app in
`tests/compat/linux/musl/`, build riproducibile da Makefile
(`MUSL_CC`/`MUSL_LIBC` configurabili, assenza toolchain =
failure rumoroso con istruzioni, mai skip). Nessun blob musl
nel repo: `ld-musl-x86_64.so.1` e `libc.so` (stessi byte, l'interp
E' libc; DT_NEEDED delle app dinamiche e' `libc.so`) sono
copiati dalla toolchain in `build/` e nell'immagine disco in
`/lib` a build time. Licenza MIT: `docs/THIRD-PARTY.md`.
App nominate e risultati: `docs/LINUX_APPLICATION_MATRIX.md`.
Provati: statiche (stdio/fileio/malloc stress/time/segnali/
fork+execve+pipe+posix_spawn/pthread mutex+condvar+TLS+fd
condivisi), dinamiche via ld-musl (hello, libreria propria
DT_NEEDED+RUNPATH con ctor/dtor/__thread, dlopen/dlsym/dlclose,
TLS exe+.so con thread), static-PIE. dlopen statico: musl lo
rifiuta onestamente (provato in musl-hello), dichiarato.

Syscall che musl richiede e che M13 ha aggiunto/corretto:
MAP_FIXED/MAP_FIXED_NOREPLACE in arena mmap e finestra brk
(segmenti ld-musl, guard mallocng), CLONE_FILES con fd table
davvero condivisa in process_t, CLONE_SYSVSEM/DETACHED,
clone shape posix_spawn (CLONE_VM|VFORK = fork eager dichiarato),
madvise MADV_FREE, gettimeofday, clock_getres, clock CPU-time,
clock_nanosleep TIMER_ABSTIME, alarm/setitimer ITIMER_REAL,
sched_get/setaffinity (solo CPU 0, scheduler SMP parziale
dichiarato), get_robust_list, getcpu, membarrier QUERY=0 onesto
(nessun comando expedited), rseq/clone3 ENOSYS espliciti
(fallback dei caller), prlimit64/getrlimit/setrlimit veri
(NOFILE enforcement con EMFILE, AS per-mmap, STACK
memorizzato/riportato ma stack main fisso dichiarato).
Log ENOSYS rate-limited (nr+pid) per discovery.

## ld-tushi vs ld-musl

`compat/linux/ld_tushi.c` resta per compatibilita' esistente
(linux-dynamic verde): auto-reloc RELATIVE, DT_NEEDED da
`/lib/<nome>`, reloc RELATIVE/GLOB_DAT/JUMP_SLOT eager/64/COPY,
hash SysV, niente TLS dinamico/dlopen/IFUNC. ld-musl reale fa
tutto il resto: ricerca DT_RPATH/RUNPATH/LD_LIBRARY_PATH e path
di default `/lib:/usr/local/lib:/usr/lib` (provati RUNPATH /lib
e default per libc.so), reloc RELA/GOT/PLT, GNU hash, TLS
dinamico, dlopen, ctor/dtor. Il kernel non interpreta
DT_NEEDED/reloc: li fa l'interp in ring 3, come su Linux.
Search path con `$ORIGIN`/readlink /proc/self/exe: NOT TESTED
(niente /proc).

## TLS, thread, segnali

FS base per-thread (arch_prctl SET_FS, CLONE_SETTLS), GS = TEB
solo personality Windows. Clone thread: stesso process_t
(refcount), fd table condivisa (M13), cwd/umask/sigaction
condivise, clear_tid azzerato + futex wake all'uscita. Segnali:
vedi LINUX_COMPATIBILITY_STATUS.md; restorer di default pagina
RX mappata dal kernel (mov rax,15; syscall), musl fornisce il
suo SA_RESTORER.

## Limiti runtime dichiarati

glibc NOT TESTED (solo audit sotto); MAP_SHARED ENOSYS (niente
tracking frame condiviso: pthread process-shared non provato);
futex solo privati (processo, indirizzo), robust list
memorizzata mai percorsa (owner-death non recuperata); niente
setuid/setgid bit su file, uid/gid unici (euid=uid), niente
supplementary groups reali, getrandom non crittografico, clock
monotonic a tick 10 ms, fd max 32 per processo, path max 127
char, stack main 32 KiB fisso, MAP_FIXED solo in arena mmap e
finestra brk (dichiarato), hint mmap ignorato, mmap file =
copia privata (niente write-back), niente /proc /dev, symlink/
hardlink EPERM, socket Linux ENOSYS.

## Audit glibc (solo requisiti, nessuna claim)

Per eseguire glibc servirebbe, oltre a quanto musl gia' usa:
ld-linux-x86-64.so.2 come PT_INTERP (il loader generalizzato lo
accetterebbe come file), symbol versioning (GLIBC_x.y version
need/def, gestito da ld-linux in ring 3), TLS con DTV e
__tls_get_addr (ld-linux), syscall aggiuntive che glibc prova
con fallback: clone3 (ENOSYS ok, fallback clone), rseq (ENOSYS
ok), membarrier (QUERY=0 ok), set_robust_list (presente),
prlimit (presente), sched_getaffinity (presente, CPU 0),
getcpu/vDSO (assente: fallback syscall), statx (presente),
faccessat2 (presente), copy_file_range/sendfile (ENOSYS,
fallback read/write), getrandom (presente non crypto),
arch_prctl (presente), sigaltstack (ENOSYS: glibc lo usa solo
su richiesta app), tunables via env, /etc/ld.so.cache e
/etc/localtime assenti (fallback dichiarati da glibc ma non
provati), NSS/dlopen di moduli (fuori scope). Nessuna
implementazione destabilizzante fatta per glibc in M13:
**glibc NOT TESTED**, nessuna app glibc eseguita.
