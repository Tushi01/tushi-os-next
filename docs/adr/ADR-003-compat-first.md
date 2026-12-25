# ADR-003 — Compatibilita' first: API nativa + layer Linux/Windows

Decisione: object/handle model nativo, VFS e loader pensati da subito per ospitare layer Win32 (PE32+) e Linux (ELF64/POSIX) sopra primitive native stabili.

Motivo: la compatibilita' non si aggiunge alla fine; condiziona handle, path, permessi e processo. Costo: design piu' lento all'inizio.

Stato: solo design in M0/M1. Nessuna compatibilita' applicativa esiste o viene dichiarata; implementazione M5/M6 misurata su app reali.
