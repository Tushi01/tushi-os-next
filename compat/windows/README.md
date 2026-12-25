# compat/windows/

Stato: **IMPLEMENTATO + TESTATO** in QEMU (M6, esteso M11 fase 5: vedi docs/COMPAT-*.md e ADR-013) per le app nominate
`win_hello`/`win_bad`; loader PE in `kernel/process.c`. Nessun claim
generico: tabella verificata in `docs/COMPAT-WINDOWS.md`. Il testo
sotto resta il contratto col loader.

Implementazione pulita da specifiche ABI pubbliche (PE/COFF, Win32):
nessun codice Wine/Windows copiato.

## Pezzi

| File | Cosa |
|---|---|
| `exec/pe32.h`, `exec/pe32.c` | Parser PE32+ puro (solo `<stdint.h>`/`<stddef.h>`, niente libc): validazione ostile, RVA→offset, relocazioni DIR64, import, export. Host-testabile e linkabile nel kernel freestanding. |
| `compat/windows/win32.h` | Header Win32 minimo nostro: tipi, costanti, prototipi delle 16 funzioni implementate, contratto TEB/PEB. |
| `compat/windows/kernel32.c` | `kernel32.dll` senza import e senza CRT, sopra le syscall native (`common/include/tushi/syscall.h`). |
| `tests/compat/windows/win_hello.c` | App console PE32+ reale, `_start` proprio, importa solo `kernel32.dll`. |
| `tests/compat/windows/win_bad.c` | App che importa `NosuchFunction` da `nosuch.dll` (inesistente): il loader deve rifiutarla in modo controllato. |
| `tests/host/test_pe32.c` | Host test del parser con PE sintetici ostili. |

## Contratto col loader (M6)

- GS punta al TEB prima del salto all'entry point:
  TEB+0x30 Self, TEB+0x60 PEB, TEB+0x68 LastErrorValue (DWORD);
  PEB+0x10 ImageBase, PEB+0x20 ProcessParameters,
  PEB+0x30 ProcessHeap = arena heap azzerata da 64 KiB.
  Costanti in `win32.h` (`TUSHI_TEB_*`, `TUSHI_PEB_*`,
  `TUSHI_WIN_HEAP_SIZE`).
- `DllEntry` **viene chiamato** dal loader (M11 fase 5, attach/
  detach + TLS callback; prima M6 non lo chiamava): lo stato
  della DLL è inizializzato pigramente. La DLL ha bisogno di
  `.data`/`.bss` scrivibili per-processo (tabella VirtualAlloc).
- Base preferite: exe `0x140000000`, `kernel32.dll` `0x180000000`.
  Entrambi hanno una vera relocazione DIR64 (puntatore assoluto
  volontario), quindi il loader può anche rilocarli.
- Entry point chiamato come una funzione (rsp % 16 == 8), come da
  ABI Windows x64.

## kernel32.dll: semantica e deviazioni dichiarate

Export (16): `GetStdHandle`, `WriteFile`, `ReadFile`,
`WriteConsoleA`, `ExitProcess`, `GetTickCount`, `GetProcessHeap`,
`HeapAlloc`, `HeapFree`, `CreateFileA`, `CloseHandle`,
`GetLastError`, `SetLastError`, `VirtualAlloc`, `VirtualFree`,
`GetCurrentProcessId`. Nessun import nella DLL (verificato con
`objdump -p`: import directory vuota).

- Handle: standard = -10/-11/-12; file = fd nativo + 0x1000.
  stdout e stderr vanno entrambi sulla console (fd 1); stdin è fd 0
  (il kernel può rispondere EBADF: errore onesto, non inventato).
- `CreateFileA`: `C:\etc\motd`, `\etc\motd`, `/etc/motd` e relativi
  diventano `/etc/motd` (niente cwd per-processo in M6: i relativi
  sono root-relativi). Qualsiasi lettera di drive è accettata e
  scartata; UNC e componenti `..` rifiutati. Disposizioni
  `OPEN_EXISTING/CREATE_ALWAYS/OPEN_ALWAYS/CREATE_NEW/
  TRUNCATE_EXISTING` mappate su `OPEN_CREATE/TRUNC/READ_ONLY/
  WRITE_ONLY`; `CREATE_NEW` usa stat+create (race dichiarata:
  l'ABI nativa non ha O_EXCL). Share mode, security attributes e
  template file ignorati. Errori nativi mappati su codici Win32
  (`ERROR_FILE_NOT_FOUND=2`, `ACCESS_DENIED=5`,
  `ALREADY_EXISTS=183`, `FILE_EXISTS=80`, ...).
- Heap: solo il process heap da 64 KiB, free-list first-fit con
  splitting e riuso vero, `HEAP_ZERO_MEMORY` supportato, niente
  coalescing dei blocchi adiacenti, niente locking (processi
  single-thread in M6). `HeapReAlloc` non implementata.
- `VirtualAlloc`: solo indirizzo scelto dal sistema
  (`lpAddress != NULL` rifiutato), `MEM_RESERVE` da solo committa
  subito (deviazione), `PAGE_EXECUTE_READWRITE` rifiutato (W^X del
  kernel), tabella di 32 allocazioni per `VirtualFree(MEM_RELEASE,
  size=0)`; `MEM_DECOMMIT` non supportato.
- `GetTickCount` = tick nativi (100 Hz) × 10. `GetLastError`/
  `SetLastError` su TEB+0x68 via GS. `OVERLAPPED` non supportato
  (deve essere NULL). Trasferimenti > 64 KiB spezzati in chunk.

## Parser PE32+: cosa valida e limiti

`pe32_parse` rifiuta (errori negativi distinti `PE32_ERR_*`): MZ/PE
assenti, `e_lfanew` fuori bounds, machine non x86-64, sezioni fuori
1..16, optional header non PE32+, `SizeOfImage` non allineato o
> 16 MiB, `ImageBase` non allineato a 64 KiB o fuori user space,
entry fuori da dati eseguibili raw-backed, sezioni con VA 0/non
allineata/fuori immagine, raw fuori dal file, sezioni W+X, overlap
VA o raw, directory import/export/reloc/TLS incoerenti.
`pe32_rva_to_offset` accetta solo header e raw data: una directory
che punta nella coda BSS (`raw_size < vsize`) fallisce.
Relocazioni: solo DIR64 e ABSOLUTE, target dentro una sezione.
Import: descriptor e thunk terminati, nomi ASCII terminati in raw
data. Export: niente forwarder (errore distinto), lookup per nome e
ordinale. Tutte le letture bounds-checked, aritmetica in `uint64_t`.

Limiti dichiarati: niente PE32 a 32 bit, niente TLS callback
(`tls_rva` è solo riportato), niente delay-load/bound import,
niente certificati, niente SEH/unwind, export max 8192, import max
256 DLL / 4096 thunk per DLL.

## App di test

`win_hello.exe` stampa in sequenza `WIN-HELLO`, `WIN-TICK-OK`,
`WIN-HEAP-OK`, `WIN-FILE-OK` (legge `C:\etc\motd` e cerca
"Benvenuto"), `WIN-VALLOC-OK` (pattern RW su 2 pagine + rifiuto
RWX), `WINDOWS-APP-OK`, poi `ExitProcess(9)`. In caso di fallimento
`WIN-FAIL-<passo>` ed exit 1. Nota onesta: il check del tick accetta
una lettura valida anche se non avanza entro il bound di spin.

`win_bad.exe` importa `nosuch.dll!NosuchFunction`: non deve mai
eseguire; se eseguisse stamperebbe `WIN-BAD-RAN` ed exit 3.

## Build (provata sull'host, output in /tmp)

```sh
clang -target x86_64-pc-windows-msvc -ffreestanding \
  -fno-stack-protector -Wall -Wextra -Werror \
  -Icommon/include -Icompat/windows \
  -c compat/windows/kernel32.c -o /tmp/kernel32.obj
lld -flavor link /dll /nodefaultlib /entry:DllEntry \
  /base:0x180000000 /implib:/tmp/kernel32.lib \
  /out:/tmp/kernel32.dll /tmp/kernel32.obj

clang -target x86_64-pc-windows-msvc -ffreestanding \
  -fno-stack-protector -mno-sse -Wall -Wextra -Werror \
  -Icompat/windows -c tests/compat/windows/win_hello.c \
  -o /tmp/win_hello.obj
lld -flavor link /entry:_start /subsystem:console \
  /base:0x140000000 /nodefaultlib /tmp/win_hello.obj \
  /tmp/kernel32.lib /out:/tmp/win_hello.exe

printf 'LIBRARY nosuch.dll\nEXPORTS\n    NosuchFunction\n' \
  > /tmp/nosuch.def
lld -flavor link /lib /def:/tmp/nosuch.def /machine:x64 \
  /out:/tmp/nosuch.lib
clang -target x86_64-pc-windows-msvc -ffreestanding \
  -fno-stack-protector -mno-sse -Wall -Wextra -Werror \
  -Icompat/windows -c tests/compat/windows/win_bad.c \
  -o /tmp/win_bad.obj
lld -flavor link /entry:_start /subsystem:console \
  /base:0x140000000 /nodefaultlib /tmp/win_bad.obj \
  /tmp/nosuch.lib /tmp/kernel32.lib /out:/tmp/win_bad.exe
```

Risultati reali (2026-12-25, clang 23): `kernel32.dll` 9728 byte,
entry 0x2920, SizeOfImage 0x6000, 16 export, import directory vuota,
reloc DIR64 a RVA 0x4000; `win_hello.exe` 5120 byte, importa solo
`kernel32.dll` (12 funzioni), reloc DIR64 a RVA 0x3000;
`win_bad.exe` 2048 byte, importa `nosuch.dll` poi `kernel32.dll`.
Il parser accetta tutti e tre i binari reali e ne percorre
import/export/reloc (verifica host separata).

Host test del parser:

```sh
gcc -std=c11 -Wall -Wextra -Werror \
  -fsanitize=address,undefined -Iexec \
  tests/host/test_pe32.c exec/pe32.c -o /tmp/test_pe32
/tmp/test_pe32   # PE32-HOST PASS=57 FAIL=0
```
