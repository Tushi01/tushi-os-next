# ADR-013 — Compat profonda M11 fase 5: thread condivisi, fork eager, ld proprio, DLL registry

Stato: accettato e implementato (2026-12-25). Estende ADR-003/008/009.

## Contesto

Fino a M6 la compat era 1 app Linux statica + 1 app Windows con
kernel32: niente pipe/segnali/fork/thread, dynamic ELF rifiutato,
DllMain mai chiamato, TLS rifiutata, una sola DLL. F9 dell'audit
M11 chiedeva un salto vero con app nominate, senza riscrivere i
sottosistemi (processi ring-3, dispatcher per-personality, VFS,
compositor restano quelli).

## Decisioni

1. **Thread = task sullo stesso `process_t`** (refcount su
   leader+thread, address space liberato all'ultimo). Resume frame
   per-task via `enter_user_frame` (SYSRET). Conseguenza: RCX non
   e' consegnabile al nuovo thread (SYSRET lo usa per RIP):
   CreateThread passa start/param sullo stack, clone li passa nei
   registri callee-saved r12/r13.
2. **Fork eager-copy dichiarato**, niente COW: copia ricorsiva
   page table utente. Semplice e corretto per le dimensioni
   attuali; costo O(memoria) dichiarato. Fork con fb/shm = ENOSYS.
3. **Segnali Linux veri ma bounded**: frame siginfo/ucontext
   completo, restorer kernel, delivery a syscall-return/eccezione/
   tick. Niente SA_RESTART, niente job control: errori onesti.
4. **Pipe/futex con polling a tick** (10 ms) interruptibile da
   segnali, invece di wait-queue nuove: riusa task_sleep, latenza
   dichiarata.
5. **Dynamic ELF con ld nostro** (`ld-tushi.so.1`), non musl:
   nessuna dipendenza esterna da scaricare/licenziare, interp
   straniero rifiutato ENOEXEC, musl/glibc NOT TESTED dichiarati.
   Relocazioni eager, niente lazy PLT/TLS dinamico/IFUNC.
6. **DLL registry per-processo** con caricamento ricorsivo da
   `/lib`, DllMain/TLS-callback via stub generato (statici) o
   wrapper kernel32 (runtime), refcount con unmap solo per moduli
   runtime. user32 parla il protocollo GUI Tushi: la finestra
   Win32 e' una finestra vera del compositor, una per processo.
7. **TLS Windows scelto, SEH dichiarato non implementato**:
   directory PE + TlsAlloc API + template per-thread; eccezioni
   restano terminazione processo.

## Conseguenze

- Prove: `linux-posix` (67 check), `linux-dynamic`,
  `win-posix`, `win-gui` in boot test permanente; leak frame
  esatto attorno a tutte le app compat.
- Limiti permanenti dichiarati in docs/COMPAT-LINUX.md e
  docs/COMPAT-WINDOWS.md (socket Linux assenti, execve ENOSYS,
  heap Win32 non thread-safe, una finestra Win32/processo).
