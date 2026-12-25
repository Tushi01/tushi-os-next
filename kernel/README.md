# kernel/

Stato: **IMPLEMENTATO + TESTATO (M2)** — entry asm con trampoline
higher-half, boot in due fasi (identity -> page table proprie),
logging strutturato con livelli (`log.c`), panic con dump registri,
self-test in-kernel (PMM/VMM W^X/heap/timer/int3), identity screen M2,
varianti FAULT_MODE per i test a fault indotto. Scheduler/processi/
user mode: M3, PIANIFICATI.

Vedi `ROADMAP.md`, `docs/MEMORY.md`, `docs/INTERRUPTS.md`.
