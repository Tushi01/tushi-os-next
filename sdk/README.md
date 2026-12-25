# sdk/ — SDK nativa (M5)

Stato: **implementata in M5** (header, crt0, libreria, linker script).
I programmi di esempio sono in `apps/` (`hello.c`, `sh.c`, `permtest.c`);
l'immagine disco si popola con `tools/mkimage.c`.

## File

- `include/tushi.h` — API pubblica: wrapper syscall (fino a 4 argomenti),
  stringhe/memoria, `printf` minimale, `malloc`/`free`, file, spawn/wait,
  mmap/munmap, `environ`/`tushi_auxv`.
- `crt0.S` — `_start`: legge argc/argv/envp/auxv dallo stack SysV costruito
  dal loader, pubblica `environ` e `tushi_auxv`, allinea lo stack, chiama
  `main(argc, argv, envp)` ed esce col suo valore di ritorno. Contiene anche
  la nota ELF `.note.tushi`.
- `libtushi.c` — implementazione freestanding (nessuna libc host).
- `user.ld` — layout a `0x400000`, segmenti page-aligned W^X
  (text RX, rodata R, data/bss RW+NX) più `PT_NOTE`.

## Riconoscimento binari nativi

Ogni binario linkato con `crt0.S` + `user.ld` porta un segmento `PT_NOTE`
con una nota ELF: `namesz=6` (`"Tushi\0"`, paddata a 4 byte), `descsz=4`,
`type=1`, `desc=1` (versione ABI, `TUSHI_ABI_VERSION`). Il loader kernel la
usa per distinguere i binari nativi da quelli Linux/Windows.

## Build di un programma

```sh
clang -target x86_64-unknown-elf -ffreestanding -fno-builtin \
  -fno-stack-protector -fno-pic -mno-red-zone -mno-mmx -mno-sse -mno-sse2 \
  -Wall -Wextra -Werror -Icommon/include -Isdk/include \
  -c sdk/crt0.S -o crt0.o
clang <stessi flag> -c sdk/libtushi.c -o libtushi.o
clang <stessi flag> -c apps/hello.c -o hello.o
ld.lld -T sdk/user.ld crt0.o hello.o libtushi.o -o hello
```

## Contratto di entry

Stack iniziale (rsp 16-allineato): `argc`, `argv[]`, `NULL`, `envp[]`,
`NULL`, auxv (`AT_PHDR/PHENT/PHNUM/PAGESZ/ENTRY/UID/EUID/GID/EGID/RANDOM`,
terminata da `AT_NULL`). L'ambiente è ereditato come set minimo fisso dal
kernel (`PATH=/bin`, `TERM=serial`, `HOME=/`). fd 0 = stdin seriale
(lettura bloccante), 1 = stdout, 2 = stderr, file da 3 in su.

Le syscall ritornano `>= 0` in caso di successo, `-TUSHI_E*` in caso di
errore (numeri/errori/flag in `common/include/tushi/syscall.h`).
`tushi_errstr()` mappa un errore nel suo nome (`"EACCES"` ecc.).

## Limiti onesti

- `printf`: solo `%s %d %i %u %x %X %c %p %%` con modificatori `l`/`ll`/`z`;
  niente larghezza/precisione/float. Specificatori ignoti stampati letterali.
- `malloc`: arena via `mmap` (minimo 64 KiB), free-list first-fit con
  splitting e coalescing; le arene non vengono mai restituite al kernel.
  Non thread-safe (i processi nativi M5 sono single-thread).
- `spawn`: massimo 8 argomenti, blob argv massimo 512 byte (limiti ABI);
  oltre, ritorna `-TUSHI_EINVAL` senza chiamare il kernel.
- Niente segnali, niente `fork`, niente thread, niente locale/errno:
  gli errori sono i valori di ritorno negativi.
- Le funzioni stringa/memoria hanno nomi e firme standard anche per
  soddisfare le chiamate che il compilatore può emettere da solo
  (`memcpy`/`memset`), ma non sono una libc completa.
