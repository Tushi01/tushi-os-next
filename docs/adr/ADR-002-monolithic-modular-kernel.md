# ADR-002 — Kernel monolitico modulare + HAL isolata

Decisione: kernel monolitico con moduli interni a interfacce definite; codice arch-specifico isolato in `arch/x86_64/` dietro una HAL.

Motivo: velocita' di sviluppo e prestazioni all'inizio, senza rinunciare a spostare servizi in userspace dopo. Alternativa microkernel scartata per costo iniziale.

Stato: design; in M1 il kernel e' minimo e l'entry asm vive in `kernel/entry.S`, la HAL vera arriva in M2.
