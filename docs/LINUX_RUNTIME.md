# Linux runtime

Come un binario Linux gira su Tushi OS NEXT (musl M13, glibc M19, audit G 2026-12-26).

## Riconoscimento e caricamento

ELF64 x86-64 ET_EXEC/ET_DYN senza PT_NOTE Tushi = personality
Linux (`kernel/process.c:load_program_image`). Segmenti PT_LOAD
mappati W^X (W+X mai), bias 0x10000000 per ET_DYN con
load_min < 1 pagina, interp a bias ASLR in [0x30000000,0x50000000). PT_DYNAMIC senza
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
ENOEXEC), range interp senza collisione (a granularita' di pagina) con
main image e finestra brk, e re-stat dopo il caricamento in
scratch come il main (inode/size/permessi/ancestors: niente
TOCTOU). Negativi provati in self-test M6: foreign
(ld-linux assente) ENOENT, malformed ENOEXEC, non-exec EACCES,
relativo ENOEXEC, interp ET_EXEC ENOEXEC, interp con PT_INTERP
ENOEXEC. L'interp gira con uid/gid del chiamante e caps azzerate
a exec: puntare PT_INTERP a un file non concede nulla che il
chiamante non potesse execare direttamente. Setuid bit memorizzabile (M14) ma mai
onorato a exec: AT_SECURE=0 sempre, dichiarato.

## Stack iniziale / auxv

SysV: argc, argv[], NULL, envp[], NULL, auxv, rsp 16-allineato,
stack 64 pagine (256 KiB, era 32 KiB: CPython in startup
lo overflowava, fix guidato SWARM2 track C) con guard implicita. Auxv: AT_PHDR/
PHENT/PHNUM/PAGESZ/ENTRY/UID/EUID/GID/EGID/RANDOM/BASE/EXECFN/
FLAGS=0/HWCAP (CPUID leaf1 EDX vero)/CLKTCK=100/SECURE=0/NULL.
Per le app dinamiche AT_PHDR/AT_ENTRY sono del programma
principale, AT_BASE e' il load bias ASLR dell'interp,
anche con load_min != 0: fixture interp-loadmin exit 47).
AT_RANDOM e' output del DRBG kernel; forza = sorgente
dichiarata a boot (rdseed/rdrand crittografica, weak-jitter
altrimenti: SECURITY.md). ASLR per-exec: stack 18 bit, mmap
28 bit, bias PIE/interp ~17 bit (AT_BASE nel range
[0x30000000,0x50000000)). Env di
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
`/lib` a build time (prerequisiti Makefile sui file toolchain:
un upgrade musl-tools ricostruisce e rinfresca le copie;
`make musl-verify`, prerequisito dell'immagine disco, verifica
ELF64/x86-64, PT_INTERP atteso di ogni binario dinamico e copie
byte-identiche alla toolchain). Licenza MIT completa:
`docs/THIRD-PARTY.md`, spedita da `make release`.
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
clock_nanosleep TIMER_ABSTIME (overflow saturato, mai wrap),
clock COARSE/BOOTTIME (stesso tick clock, niente suspend),
alarm/setitimer/getitimer ITIMER_REAL per-processo (disarmato
a execve/fork), sched_get/setaffinity (solo CPU 0, mask con
altre CPU EINVAL), get_robust_list anche di altro task stesso
uid, getcpu (tcache non-NULL EINVAL), membarrier QUERY=0 onesto
(nessun comando expedited), rseq/clone3 ENOSYS espliciti
(fallback dei caller), prlimit64/getrlimit/setrlimit veri
(NOFILE con EMFILE e dup2/dup3/F_DUPFD oltre limite
EBADF/EINVAL, AS per-mmap e su mremap-grow/brk, STACK
memorizzato/riportato ma stack main fisso dichiarato).
Log ENOSYS/mmap-fail/clone-fail rate-limited per discovery.
Tabella fd condivisa serializzata da mutex per-processo
(ordine fd_mutex -> g_fs_mutex) con pin refcount su ogni
operazione: regressione musl-review (churn+fork+leak).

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
(/proc esiste da M14 ma self/exe non e' implementato: ENOENT
onesto). PT_INTERP e exec attraverso symlink: provati M14.

## TLS, thread, segnali

FS base per-thread (arch_prctl SET_FS, CLONE_SETTLS), GS = TEB
solo personality Windows. Clone thread: stesso process_t
(refcount), fd table condivisa (M13), cwd/umask/sigaction
condivise, clear_tid azzerato + futex wake all'uscita. Segnali:
vedi LINUX_COMPATIBILITY_STATUS.md; restorer di default pagina
RX mappata dal kernel (mov rax,15; syscall), musl fornisce il
suo SA_RESTORER.

## Limiti runtime dichiarati

glibc provata solo per le app nominate sotto (track C);
MAP_SHARED vero su file regolare M16 (page cache, writeback
msync/munmap/exec/exit; MAP_SHARED anon e MAP_SHARED|FIXED ENOSYS (MAP_FIXED privato implementato), oltre EOF zeri
non SIGBUS, read/write incoerenti fino a writeback, shm
POSIX su file /tmp/.shm-* persistente) e su memfd (shm
nativo vero, M20; prot non enforced: mapping sempre RW+NX,
offset deve essere 0, dichiarato); futex privati e
process-shared (frame fisico, mutex pshared provato),
robust list
memorizzata mai percorsa (owner-death non recuperata); niente
setuid/setgid memorizzati mai onorati, uid/gid unici (euid=uid), niente
supplementary groups reali, getrandom DRBG con forza
condizionale (RDSEED/RDRAND se CPUID li dichiara, altrimenti
weak-jitter dichiarato NON CSPRNG: SECURITY.md), clock
monotonic a tick 10 ms, fd max 32 per processo, path max 127
char, stack main 256 KiB fisso, MAP_FIXED solo in arena mmap e
finestra brk (dichiarato), hint mmap ignorato, mmap file MAP_PRIVATE =
copia privata (niente write-back), MAP_SHARED = page cache
con write-back (M16), /proc snapshot a open senza
self/exe/fd/maps, /dev namespace read-only e tty senza termios,
hardlink EPERM (symlink veri M14). IPC/socket (track D): epoll/eventfd/timerfd/
signalfd/select/pselect veri; AF_UNIX stream+dgram con path VFS
(file regolare, permessi modo) e abstract; AF_INET TCP/UDP
loopback locale completo + TCP/UDP esterni persistenti M17
(connect blocking/nonblock, refused/RST/timeout, opzioni
complete), DNS musl getaddrinfo via UDP (resolv.conf da lease
DHCP), TLS client Mbed TLS 3.6.2 con verifica
certificato+hostname (musl-net exit 53, musl-tls exit 54 vs
peer harness); Internet reale/slirp egress NOT TESTED, listen
esterno EOPNOTSUPP; pool 32 oggetti, dgram locale <=1024 B /
esterno <=1472 B, ring stream 4 KiB, epoll 32 entry/maxevents 128,
SCM_RIGHTS solo memfd/pipe verso il bridge Wayland (max 4
fd per sendmsg, fd anche server->client per keymap/
clipboard; generico altrove EINVAL), epoll annidato EINVAL. Pathname AF_UNIX:
connect/sendto verificano identity inode+generation del
file socket e write permission (audit G); bind su symlink
dangling EADDRINUSE.

## glibc reale (SWARM track C, 2026-12-25)

App in `tests/linux-compat/glibc/` compilate NON modificate
con gcc host contro glibc host (Ubuntu 24.04, glibc 2.39):
PT_INTERP `/lib64/ld-linux-x86-64.so.2`, DT_NEEDED
`libc.so.6`, symbol versioning GLIBC_2.x. Nessun blob nel
repo: `ld-linux-x86-64.so.2`, `libc.so.6`, `libpcre2-8.so.0`,
`libacl.so.1`, `libselinux.so.1` e i binari di sistema non
modificati `/usr/bin/sed` + `/usr/bin/grep` sono copiati
dall'host a build time in `build/` e nell'immagine
(`/lib64/ld-linux-x86-64.so.2`,
`/lib/x86_64-linux-gnu/*.so`: le trusted dir di ld-linux
stesso, nessuna `/etc/ld.so.cache` presente e ld-linux
ricade sulla ricerca per directory, provato). Licenze
(LGPL/GPL/BSD/public domain) dichiarate in THIRD-PARTY.md,
spedita da `make release`. `make glibc-verify` (prerequisito
dell'immagine): PT_INTERP esatto, DT_NEEDED attesi, copie
byte-identiche all'host (anti-stale come musl). Assenza
file host = failure rumoroso, mai skip.

Cosa fa ld-linux in ring 3 (il kernel non interpreta nulla):
self-reloc (RELR/RELATIVE), apertura DT_NEEDED nelle trusted
dir, mapping segmenti con MAP_PRIVATE|MAP_DENYWRITE|
MAP_EXECUTABLE (MAP_COPY) + MAP_FIXED sopra una reservation
PROT_NONE, reloc RELA/GOT/PLT lazy, IRELATIVE/IFUNC
(multiarch memcpy/strlen/strtod provati), symbol versioning
need/def, TLS con DTV e `__tls_get_addr`, RELRO via mprotect
(osservato su libc/ld-linux/exe), ctor/init array, poi
`__libc_start_main`. Il kernel fornisce: PT_INTERP
generalizzato (interp ET_DYN a bias ASLR, AT_BASE=bias),
auxv (AT_PHDR/ENTRY/BASE/RANDOM/HWCAP/PAGESZ/UID...; niente
AT_SYSINFO_EHDR: nessun vDSO, glibc ricade sulle syscall,
provato), arch_prctl SET_FS, set_tid_address,
set_robust_list, prlimit64, sched_getaffinity (CPU 0),
getrandom (DRBG, sorgente seed condizionale dichiarata in
SECURITY.md), statx/faccessat2 presenti.

Fix guidati da glibc (track C): mmap accetta
MAP_DENYWRITE/MAP_EXECUTABLE/MAP_LOCKED (prima EINVAL:
"failed to map segment from shared object" di ld-linux;
copia privata, deny-write sul file non modellato,
dichiarato); mincore (27) vero, walk PTE present-bit
(grep-sys lo sonda sul suo mmap di input; prima ENOSYS
ripetuto); copy_file_range (326) vero tra file regolari
(pread/pwrite su fd pinnati, offset NULL/espliciti,
overlap stesso inode EINVAL, cap 1 MiB/chiamata
dichiarato). uname integrato M14: `TushiOS 0.14.0 x86_64`
accettato da glibc 2.39 (nessun "kernel too old": il check
versione non scatta con sysname non-Linux), provato da
glibc-hello (`GLIBC-UNAME TushiOS 0.14.0 x86_64` assertito
in boot_test, coerente con BusyBox `uname -r` = 0.14.0).

ENOSYS residui track C chiusi da SWARM2 track E (glibc2,
2026-12-26): statfs/fstatfs (137/138) veri con geometria
TushiFS reale (magic TUSH, blocchi/inode liberi contati),
sigaltstack (131) vero per-thread con delivery SA_ONSTACK
reale (uc_stack nel frame, restore in sigreturn; fork
eredita, execve disabilita, clone no), sendfile (40) vero
file->file/pipe/console/socket (cap 1 MiB/chiamata
dichiarato). Provati da glibc-syscall exit 55; sed-sys/
grep-sys li esercitano senza fallback.
clone3/rseq ENOSYS espliciti e membarrier QUERY=0: fallback
glibc a clone/niente, pthread provato (glibc-pthread2 exit
56: barrier/rwlock/spin/once/key+dtor/sem/ricorsivo/
trylock/timedwait/cancel). /etc/ld.so.cache e /etc/localtime
assenti (fallback provato); locale C.UTF-8 reale da
/usr/lib/locale/C.utf8/LC_* host copiati a build time
(setlocale LC_ALL + CODESET UTF-8 + multibyte assertiti,
glibc-syscall); altre locale NOT TESTED. dlopen/NSS provati
(glibc-dlopen exit 54): dlopen di libglibctest.so locale
(ctor/TLS/dlsym/dladdr/dlclose) e libm.so.6 per soname,
NSS files via libnss_files.so.2 host + /etc/nsswitch.conf
(files) su /etc/passwd+group reali; altri backend NSS,
tunables, IFUNC oltre quelli esercitati, stack main 256 KiB
(64 pagine, alzato da 32 KiB per CPython reale track C;
glibc ci sta per le app nominate; thread stack da
RLIMIT_STACK riportato): limiti dichiarati. /proc M14
presente (self/cmdline/stat/status, meminfo/cpuinfo/
uptime/version/mounts; self/exe+fd+maps ENOENT dichiarato),
non esercitato da app glibc nominate. Binari sistema
glibc2 nominati: ls/cat/cp/mkdir/rm/head/wc/mawk non
modificati exit 0 (sequenza mkdir/cp/cat/mawk/rm in /home);
sort escluso dichiarato (libcrypto 5,3 MiB > spazio libero
disco 16 MiB), gawk escluso per dipendenze (mawk scelto).
Claim solo app nominate in LINUX_APPLICATION_MATRIX.md;
nessuna claim generica "compatibile glibc".
