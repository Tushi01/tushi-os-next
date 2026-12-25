# Roadmap — Tushi OS NEXT

Stato sincronizzato con la realta' del codice. Etichette: IMPLEMENTATO+
TESTATO / IMPLEMENTATO NON TESTATO / PIANIFICATO / NOT TESTED.
SKIP non conta mai come PASS.

## M0 — Fondazione — IMPLEMENTATO
Struttura repo, coding standard, build clang/lld con un
comando, script QEMU, CI (build + host test; boot QEMU in CI NOT TESTED),
documentazione e ADR-001..005.

## M1 — Primo boot — IMPLEMENTATO + TESTATO (prove in TESTING.md)
Bootloader UEFI proprio: carica `kernel.elf` dall'ESP, mappa i PT_LOAD,
GOP framebuffer, RSDP ACPI, memory map, ExitBootServices con retry,
boot-info versionata, salto al kernel. Kernel: COM1, validazione
boot-info, accounting RAM, identity screen, panic, halt pulito.
Test: unit host + boot QEMU con marker seriali e screendump + negativi
(kernel assente/corrotto).
Limiti onesti: niente W^X per-segmento (M2), niente Secure Boot,
hardware reale NOT TESTED.

## M2 — Kernel foundation — IMPLEMENTATO + TESTATO (prove in TESTING.md)
Prove registrate in TESTING.md; screenshot docs/m2-boot.png.
- Kernel higher-half a 0xFFFFFFFF80000000 (mcmodel=kernel), caricato
  fisicamente a 1 MiB, entry tradotta VA->PA dai PT_LOAD (ADR-006).
- GDT propria (segmenti user preparati, non usati) + TSS/IST1 per
  double fault; IDT con stub eccezioni 0-31, dump registri, #BP
  riprendibile (docs/INTERRUPTS.md).
- PMM bitmap dalla memory map UEFI; VMM 4 livelli proprio: direct
  map RAM, framebuffer con PAT write-combining, W^X per segmento,
  EFER.NXE + CR0.WP, guard page sugli stack (docs/MEMORY.md).
- Heap kernel kmalloc/kfree: free-list con coalescing su arena
  fissa da 1 MiB mappata a pagine 4 KiB (crescita dinamica: M3).
- PIC 8259 rimappato (APIC/SMP rimandati, ADR-006), PIT 100 Hz con
  tick (sleep con lo scheduler M3).
- Logging strutturato, HAL arch/x86_64.
Limiti dichiarati fin da ora: niente user space (M3), niente swap,
niente APIC/SMP, hardware reale e Secure Boot NOT TESTED.

## M3 — Multitasking — IMPLEMENTATO + TESTATO (prove in TESTING.md)
Scheduler preemptive su PIT (quanto 3 tick, 3 priorita'), context
switch asm, thread kernel, mutex/semaforo/spinlock IRQ-safe,
processi ring 3 con address space per-processo e loader ELF64
minimale W^X, syscall native SYSCALL/SYSRET (ADR-007) con
validazione puntatori utente, IPC mailbox bloccante, isolamento
fault utente, exit/wait con reap completo. Screenshot
docs/m3-boot.png, dettagli docs/SCHEDULER.md.
Limiti: un thread per processo, programmi embedded, niente
segnali/mmap utente, SMP/APIC NOT TESTED.

## M4 — Storage e filesystem — IMPLEMENTATO + TESTATO (prove in TESTING.md)
PCI legacy scan, VirtIO block transitional (polling, bounce DMA),
block device abstraction, TushiFS v1 (superblock CRC32, bitmap,
inode con checksum, indiretto, directory), VFS con fd per-processo
collegati alle syscall. Persistenza provata su due boot stessa
immagine, immagine corrotta rifiutata. Screenshot docs/m4-boot.png,
dettagli docs/STORAGE.md.
Limiti: niente journaling, permessi non enforced, niente
AHCI/NVMe/USB, hardware reale NOT TESTED.

## M5 — Userspace e fondamenta compat — PIANIFICATO
Loader nativo + ELF64 + PE32+, strutture di processo (PEB/TEB lato
Windows, auxv lato Linux), syscall ABI nativa, design POSIX e Win32,
suite di compatibilita' iniziali.

## M6 — Supporto app Linux e Windows — PIANIFICATO
Syscall Linux, POSIX, dynamic linking; esecuzione PE, Win32 API, DLL
loading. Avanzamento misurato solo su applicazioni reali testate,
mai claim generici di compatibilita'.

## M7 — Grafica e desktop — PIANIFICATO
Rendering software, display server, compositor, window manager, input,
Tushi Desktop (dock, top bar, notifiche, settings), light/dark.

## M8 — Applicazioni native — PIANIFICATO
Explorer, Terminal, Settings, Task Manager, Calculator, Text, Store.

## M9 — Hardware e networking — PIANIFICATO
AHCI/NVMe, USB HID, audio, stack di rete (Ethernet/ARP/IPv4/ICMP/UDP/
DHCP, poi TCP/DNS), test su hardware reale con HCL onesta.

## M10 — Release engineering — PIANIFICATO
Installer, ISO/USB bootabile, update firmati con rollback, recovery,
documentazione di release, suite di release.
