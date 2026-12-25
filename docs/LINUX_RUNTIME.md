# Linux runtime

Come un binario Linux gira su Tushi OS NEXT (audit M12, main M11).

## Riconoscimento e caricamento

ELF64 x86-64 ET_EXEC/ET_DYN senza PT_NOTE Tushi = personality
Linux (`kernel/process.c:process_spawn`). Segmenti PT_LOAD mappati
W^X (W+X mai), bias 0x10000000 per ET_DYN con load_min < 1 pagina.
PT_DYNAMIC senza interp (static-PIE) = ENOEXEC. PT_INTERP accettato
solo `/lib/ld-tushi.so.1`; musl/glibc ld = ENOEXEC onesto
(NOT TESTED, M13).

## Stack iniziale

SysV: argc, argv[], NULL, envp[], NULL, auxv (AT_PHDR/PHENT/
PHNUM/PAGESZ/ENTRY/UID/EUID/GID/EGID/RANDOM/BASE/EXECFN/NULL),
rsp 16-allineato, stack 8 pagine con guard implicita (sotto lo
stack niente e' mappato). Env di default allo spawn kernel:
PATH/TERM/HOME/USER fissi (execve M12: envp del chiamante).

## ld-tushi (nostro dynamic linker)

`compat/linux/ld_tushi.c` + `libtushilinux.so.1` (stub):
auto-reloc RELATIVE, DT_NEEDED da `/lib/<nome>` (niente `/` nel
nome), reloc RELATIVE/GLOB_DAT/JUMP_SLOT eager/R_X86_64_64/COPY,
hash SysV, W^X via mprotect dopo reloc, salto entry con stack
originale. Niente TLS dinamico, IFUNC = LD-FAIL exit 127, dlopen
assente. Provato da linux-dynamic (exit 12).

## TLS, thread, segnali

FS base per-thread (arch_prctl SET_FS, CLONE_SETTLS), GS = TEB
solo personality Windows. Clone thread: stesso process_t
(refcount), fd table copiata, clear_tid azzerato + futex wake
all'uscita. Segnali: vedi LINUX_COMPATIBILITY_STATUS.md; restorer
di default pagina RX mappata dal kernel (mov rax,15; syscall).

## Limiti runtime dichiarati

Niente libc vera eseguita (musl/glibc NOT TESTED), niente
setuid/setgid bit su file (perms 0777: nessuna escalation
possibile), uid/gid unici (euid=uid), niente supplementary groups
reali, getrandom non crittografico, clock monotonic a tick 10 ms,
futex solo privati (processo, indirizzo), fd max 32 per task,
path max 127 char, file max TushiFS (vedi fs/tushifs.h).
