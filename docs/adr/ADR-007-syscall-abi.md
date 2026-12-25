# ADR-007 — ABI syscall nativa (M3)

Stato: **Accettata e implementata** (2026-12-25, M3).

## Decisione

- Ingresso con istruzione `SYSCALL`/`SYSRET` (STAR/LSTAR/SFMASK,
  EFER.SCE). Registri in stile Linux — numero in `rax`, argomenti
  `rdi, rsi, rdx, r10, r8, r9`, ritorno in `rax`, `rcx`/`r11`
  clobbered dalla CPU, tutti gli altri preservati — così il layer
  di compatibilità Linux (M6) è una traduzione sottile e non un
  secondo ingresso.
- Errori come valori negativi `-TUSHI_E*` in `rax`, mai panic per
  input utente. Numeri e codici in `common/include/tushi/syscall.h`,
  condivisi kernel/userspace.
- Puntatori utente sempre validati e copiati
  (`copy_from_user`/`copy_to_user`: range canonico, ogni pagina
  present+USER, WRITE per le destinazioni). Trasferimento massimo
  64 KiB per chiamata.
- Niente `swapgs` su single CPU: il blocco per-CPU è raggiunto con
  indirizzamento RIP-relative da testo kernel (inaccessibile da
  ring 3) e lo stack utente è salvato nel frame sullo stack kernel.
  Motivo: una syscall che blocca o esce cambia contesto a metà
  ingresso; l'accoppiamento swapgs ingresso/uscita si romperebbe e
  lo stato GS trapelerebbe tra processi (bug reale trovato e
  corretto in M3). GS resta 0 in entrambi i modi; blocchi GS
  per-CPU arrivano con SMP.
- Handle model (ADR-003): i fd sono indici in una tabella
  per-processo; IPC è a mailbox per processo con messaggi fissi da
  64 byte. Il layer Win32 (M5/M6) mapperà HANDLE su questa tabella.

## Conseguenze e limiti

- Un solo thread per processo in M3; thread utente e `clone`
  arrivano con il loader/SDK M5.
- Niente segnali, niente `mmap` utente ancora: la memoria utente è
  quella dei segmenti ELF + stack con guard page.
