# kernel/

Stato: **IMPLEMENTATO + TESTATO** in QEMU (M2-M10) — entry asm
trampoline higher-half, boot in due fasi, logging (`log.c`), panic con
dump, scheduler/processi ring 3 (`sched.c`, `process.c`), syscall
native + Linux (`syscall.c`), display/shm (`display.c`), rete IPv4
(`net.c`), ACPI (`acpi.c`), SHA-256/update (`sha256.c`,
`update_pkg.h`), self-test in-kernel `m3/m4/m5/m6/m9_test.c` (vedi
audit M11 F4), varianti FAULT_MODE per i fault indotti.

Vedi `ROADMAP.md`, `docs/MEMORY.md`, `docs/INTERRUPTS.md`.
