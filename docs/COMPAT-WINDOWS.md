# Compatibilita' Windows — copertura (M6, verificata)

> Stati aggiornati **dopo** i test QEMU M6 (2026-12-25).
> `SUPPORTATA+TESTATA` = esercitata dall'app testata qui sotto.
> `IMPLEMENTATA NON TESTATA` = export presente nella nostra
> kernel32, non ancora esercitata da un'app. API assenti: l'import
> non si risolve e il loader rifiuta l'immagine con errore
> controllato (mai successo finto, mai crash).

## App testate (una per una, nessuna claim generica)

| App | Tipo | Prova |
|-----|------|-------|
| `win_hello` (`tests/compat/windows/win_hello.c`, `/bin/win-hello.exe`) | PE32+ console, clang/lld-link target Windows, `_start` proprio senza CRT, importa solo `kernel32.dll` (la nostra) | Marker `WIN-HELLO/TICK-OK/HEAP-OK/FILE-OK/VALLOC-OK`, `WINDOWS-APP-OK` x2 (base preferita 0x140000000 + base forzata 0x150000000 con relocazioni DIR64, `PE-RELOC-OK`), exit code 9 |
| `win_bad` (`tests/compat/windows/win_bad.c`, `/bin/win-bad.exe`) | PE32+ che importa `NosuchFunction` da `nosuch.dll` | Loader rifiuta: `PE-REJECT-OK`, codice mai eseguito (`WIN-BAD-RAN` assente) |

Nessuna app Windows di terzi e nessun binario con CRT MSVC e'
stato eseguito. Solo la nostra kernel32 pulita (clean-room da
specifiche ABI pubbliche), caricata da `/lib/kernel32.dll`.

## Loader PE32+

Parsing/validazione rigorosa (`exec/pe32.c`, host test 57),
sezioni mappate W^X per caratteristiche (W+X rifiutata), header
RO+NX, relocazioni base DIR64 applicate se base != preferita,
import resolution + IAT patching solo per `kernel32.dll`
(case-insensitive), export lookup per nome/ordinale, forwarder
rifiutati. TEB/PEB reali in memoria utente, GS base = TEB
(per-task, switchato dallo scheduler); PEB.ImageBaseAddress,
ProcessParameters, ProcessHeap popolati; heap arena 64 KiB.
Entry: RCX=image base, RDX=PEB, return address finto 0.
**DllMain non chiamato** (dichiarato). TLS directory = rifiuto
`ENOEXEC`. Niente SEH, TLS, delay-import, forwarding, altre DLL.

## API kernel32 (nostra, `compat/windows/kernel32.c`)

| API | Stato | Note |
|-----|-------|------|
| GetStdHandle | SUPPORTATA+TESTATA | -10/-11/-12 |
| WriteFile | SUPPORTATA+TESTATA | console + file |
| ReadFile | SUPPORTATA+TESTATA | file; handle tradotti fd+0x1000 |
| WriteConsoleA | IMPLEMENTATA NON TESTATA | delega a WriteFile |
| ExitProcess | SUPPORTATA+TESTATA | exit code a wait |
| GetTickCount | SUPPORTATA+TESTATA | tick PIT x10 ms |
| GetProcessHeap | SUPPORTATA+TESTATA | via GS:[0x60] -> PEB+0x30 (prova TEB/PEB) |
| HeapAlloc | SUPPORTATA+TESTATA | free-list/bump, HEAP_ZERO_MEMORY |
| HeapFree | SUPPORTATA+TESTATA | riuso reale |
| CreateFileA | SUPPORTATA+TESTATA | `C:\etc\motd`/`\etc\motd`/`/etc/motd` -> `/etc/motd`; GENERIC_READ/WRITE, OPEN_EXISTING/CREATE_ALWAYS/OPEN_ALWAYS/CREATE_NEW; errori INVALID_HANDLE_VALUE + last error |
| CloseHandle | SUPPORTATA+TESTATA | |
| GetLastError | IMPLEMENTATA NON TESTATA | TEB.LastErrorValue |
| SetLastError | IMPLEMENTATA NON TESTATA | |
| VirtualAlloc | SUPPORTATA+TESTATA | MEM_RESERVE\|COMMIT -> mmap nativa; PAGE_EXECUTE_READWRITE rifiutata |
| VirtualFree | SUPPORTATA+TESTATA | MEM_RELEASE size=0, tabella allocazioni |
| GetCurrentProcessId | IMPLEMENTATA NON TESTATA | |
| qualsiasi altra | NON IMPLEMENTATA | import non risolto -> rifiuto loader controllato |
