# libc/

Stato: **PIANIFICATO** — nessuna libc nativa/POSIX completa. Esiste la
SDK nativa (`sdk/`: crt0, libtushi con wrapper syscall, stringhe,
printf minimale, malloc su mmap), che non e' una libc: niente
segnali/fork/thread/locale/errno. Le app Linux con libc vera
(glibc/musl) non sono ancora eseguite: vedi `docs/COMPAT-LINUX.md`.
