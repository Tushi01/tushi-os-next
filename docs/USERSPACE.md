# Userspace nativo (M5)

## Exec da filesystem

`process_spawn` (kernel/process.c) carica un eseguibile da
TushiFS per path: stat + permesso execute, lettura intera del
file (cap 4 MiB) in una finestra scratch kernel serializzata da
mutex, riconoscimento formato dai magic:

- ELF64 con nota Tushi (PT_NOTE nome `Tushi`, tipo 1, desc =
  versione ABI 1) = **nativo**;
- ELF64 senza nota = **Linux** (docs/COMPAT-LINUX.md);
- PE32+ = **Windows** (docs/COMPAT-WINDOWS.md);
- `PT_INTERP` (dynamic linking) = rifiuto `ENOEXEC`, NOT TESTED.

PT_LOAD mappati W^X (W+X rifiutata dal parser), ET_DYN con bias
se load_min < 1 pagina, stack utente 8 pagine NX con guard,
frame accounting esatto su ogni path di errore. I binari embedded
restano solo per i self-test M3/M4 dichiarati.

Stack iniziale SysV: `[rsp]=argc`, argv, NULL, envp
(`PATH=/bin`, `TERM=serial`, `HOME=/`), NULL, auxv
(AT_PHDR/PHENT/PHNUM/PAGESZ/ENTRY/UID/EUID/GID/EGID/RANDOM).
AT_RANDOM e' xorshift da tick/pid: non crittografico.

## Syscall native (ABI v1, ADR-007/008)

Numeri in `common/include/tushi/syscall.h`: write 0, exit 1,
getpid 2, yield 3, sleep 4, ipc_send 5, ipc_recv 6, open 7,
read 8, close 9, seek 10, stat 11, listdir 12, **spawn 13**
(path, argv blob NUL-separato terminato da stringa vuota, max
512 B/8 arg), **wait 14** (solo figli, exit code), **mmap 15**
(anonima, W+X rifiutata, max 64 MiB), **munmap 16**, **ticks 17**,
**chmod 18** (solo root), **mkdir 19**, **unlink 20**,
**getuid 21**, **setuid 22** (solo root). fd 0 stdin seriale
bloccante (IRQ4 + ring 1024 B), 1 stdout, 2 stderr, file da 3.
Errori negativi `-TUSHI_E*`. Open: access mode fissato all'open
(default read+write per compat M4; flag READ_ONLY/WRITE_ONLY),
mismatch read/write = EBADF.

## Permessi

Owner uid nell'inode: uid 0 bypassa, il proprietario usa i bit
owner, gli altri i bit other; chmod solo owner o root. Exec
richiede x, create/unlink/mkdir w+x sulla directory padre,
listdir r+x, e x su ogni directory antenata. Generation
nell'inode: un fd aperto non viene rediretto da unlink+recreate.
Niente kill/Ctrl-C ancora (dichiarato): un processo in loop senza
syscall non e' interrompibile dalla console.

## SDK e programmi

`sdk/` (header `tushi.h`, crt0 che parsa argc/argv/envp/auxv,
libtushi con wrapper syscall + string/memory + printf minimale,
linker script base 0x400000 W^X con nota Tushi). Programmi in
`apps/`: `hello` (argv/env/auxv/mmap, exit 42 con arg `world`),
`sh` (shell ring 3: help/ls/cat/echo/run/exit; interattiva su
seriale con prompt `tushi> `, respawnata da init; `--selftest`
legge `/etc/shell-script`), `permtest` (uid 1000 deve ricevere
EACCES su `/etc/secret` 0600).

## Immagine disco

`tools/mkimage` (host) formatta TushiFS e popola `/bin`, `/lib`,
`/etc` (+ `/etc/motd`, `/etc/shell-script`) in modo riproducibile
da `make`: `build/disk.img` completa, `build/disk-m5.img` senza
app compat. `/etc/secret` e' creato dal self-test kernel.
