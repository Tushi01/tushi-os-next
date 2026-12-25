# Compatibilita' Windows — copertura (M11 fase 5, verificata)

> Stati aggiornati **dopo** i test QEMU M11 fase 5 (2026-12-25).
> `SUPPORTATA+TESTATA` = esercitata da un'app nominata qui sotto.
> `IMPLEMENTATA NON TESTATA` = export presente nelle nostre DLL.
> API assenti: import non risolto -> loader rifiuta l'immagine con
> errore controllato. Nessuna claim generica.

## App testate (una per una)

| App | Tipo | Prova |
|-----|------|-------|
| `win-hello.exe` | PE32+ console, importa solo la nostra `kernel32.dll` | `WIN-HELLO/TICK-OK/HEAP-OK/FILE-OK/VALLOC-OK`, `WINDOWS-APP-OK` x2 (base preferita + forzata, `PE-RELOC-OK`), exit 9 |
| `win-bad.exe` | PE32+ che importa `nosuch.dll` | Loader rifiuta `PE-REJECT-OK`, codice mai eseguito |
| `win-posix.exe` | PE32+ console, kernel32 nostra | `WIN-MODULE-OK`, `TESTDLL-ATTACH/DETACH`, `WIN-LOADLIBRARY-OK`, `WIN-THREAD-OK`, `WIN-POSIX-APP-OK`, exit 21 |
| `win-gui.exe` | PE32+ GUI, importa kernel32 + la nostra `user32.dll` | `WIN-GUI-CREATE/PAINT/DESTROY/APP-OK`, finestra vera nel compositor (`WINDOW-OPEN Win32App` -> `WINDOW-CLOSED Win32App`), exit 22, lanciata da shell con desktop attivo |

Nessuna app Windows di terzi e nessun binario con CRT MSVC e'
stato eseguito. Le DLL sono nostre, clean-room da specifiche ABI
pubbliche, caricate da `/lib/<basename>`.

## Loader PE32+ e DLL (fase 5)

Parsing/validazione rigorosa (`exec/pe32.c`), sezioni W^X,
relocazioni DIR64, **registry moduli per-processo**: import
statici risolti ricorsivamente da `/lib/<basename-lowercase>`
(solo basename, niente path), base preferita se libera altrimenti
slot allocato senza overlap, export lookup per nome/ordinale
dall'immagine mappata (forwarder rifiutati `ENOSYS`).
**DllMain chiamato** (attach in ordine dipendenze via stub
generato, detach da FreeLibrary; ritorno FALSE = exit 225 prima
dell'app / LoadLibrary fallisce con `ERROR_DLL_INIT_FAILED`).
**TLS directory PE**: indice implicito allocato, template copiato
in blocco per-thread, callback chiamate (attach/detach), nuovi
thread ricevono copia fresca del template. TEB 2 pagine con
TlsSlots inline a +0x1480 e bitmap allocazione a +0x1680.
**LoadLibraryA/FreeLibrary** con refcount: seconda load = stesso
base senza ri-attach, free finale = detach + unmap (moduli
importati staticamente decrementati ma mai smappati, dichiarato).
`GetModuleHandleA/GetProcAddress` (nome e ordinale).
Niente SEH (`.pdata` ignorato, eccezioni = terminazione processo),
delay-import, forwarding, API set, DLL fuori da `/lib`.

## API kernel32 (nostra, `compat/windows/kernel32.c`)

| API | Stato | Note |
|-----|-------|-------|
| GetStdHandle/WriteFile/ReadFile/WriteConsoleA | SUPPORTATA+TESTATA | console + file, handle fd+0x1000 |
| CreateFileA/CloseHandle | SUPPORTATA+TESTATA | path `C:\etc\motd` -> `/etc/motd` |
| ExitProcess | SUPPORTATA+TESTATA | termina tutti i thread |
| GetTickCount/GetCurrentProcessId | SUPPORTATA+TESTATA | |
| GetProcessHeap/HeapAlloc/HeapFree | SUPPORTATA+TESTATA | arena 64 KiB; **non thread-safe** dichiarato |
| VirtualAlloc/VirtualFree | SUPPORTATA+TESTATA | W+X rifiutata; tabella non thread-safe |
| GetLastError/SetLastError | SUPPORTATA+TESTATA | TEB.LastErrorValue |
| LoadLibraryA/FreeLibrary | SUPPORTATA+TESTATA | refcount, DllMain, TLS callback |
| GetModuleHandleA/GetProcAddress | SUPPORTATA+TESTATA | errori 126/127 |
| TlsAlloc/TlsFree/TlsGetValue/TlsSetValue | SUPPORTATA+TESTATA | valori per-thread |
| CreateThread/ExitThread/GetCurrentThreadId | SUPPORTATA+TESTATA | stack fisso 64 KiB, niente CREATE_SUSPENDED |
| WaitForSingleObject/GetExitCodeThread | SUPPORTATA+TESTATA | solo handle thread; timeout ms |
| Sleep | IMPLEMENTATA NON TESTATA | granularita' 10 ms |
| qualsiasi altra | NON IMPLEMENTATA | import non risolto -> rifiuto loader |

## API user32 (nostra, `compat/windows/user32.c`)

Una finestra per processo (dichiarato), finestra vera nel
compositor Tushi via protocollo GUI (shm + IPC): input desktop ->
`WM_KEYDOWN/WM_KEYUP/WM_MOUSEMOVE/WM_LBUTTONDOWN/UP`, richiesta
chiusura -> `WM_CLOSE`, resize -> `WM_SIZE` con nuova surface.

| API | Stato | Note |
|-----|-------|-------|
| RegisterClassA/CreateWindowExA/ShowWindow/UpdateWindow | SUPPORTATA+TESTATA | classe singola, titolo in compositor |
| GetMessageA/TranslateMessage/DispatchMessageA | SUPPORTATA+TESTATA | TranslateMessage niente WM_CHAR (dichiarato) |
| DefWindowProcA | SUPPORTATA+TESTATA | WM_CLOSE -> DestroyWindow |
| DestroyWindow/PostQuitMessage | SUPPORTATA+TESTATA | GUI_BYE al desktop |
| BeginPaint/EndPaint | SUPPORTATA+TESTATA | EndPaint = DAMAGE |
| CreateSolidBrush/FillRect/TextOutA/SetTextColor/GetClientRect | SUPPORTATA+TESTATA | disegno via gfx SDK sulla surface |
| qualsiasi altra | NON IMPLEMENTATA | import non risolto -> rifiuto loader |

## testdll.dll (nostra, prova runtime)

`compat/windows/testdll.c`: DllMain attach/detach con marker,
export `TestAdd/TestAttachCount/TestDetachCount/
TestCallbackCount/TestTlsValue/TestTlsSet`, TLS implicito
(`__declspec(thread)` con template 0x1234 + callback) — tutto
esercitato da `win-posix.exe` via LoadLibrary/GetProcAddress.
