# Roadmap — Tushi OS NEXT

Stato sincronizzato con la realta' del codice. Etichette: IMPLEMENTATO+
TESTATO / IMPLEMENTATO NON TESTATO / PIANIFICATO / NOT TESTED.
SKIP non conta mai come PASS.

## M0 — Fondazione — IMPLEMENTATO
Struttura repo, coding standard, build clang/lld riproducibile con un
comando, script QEMU, CI (build + host test; boot QEMU in CI NOT TESTED),
documentazione e ADR-001..005.

## M1 — Primo boot — IMPLEMENTATO (prove in TESTING.md)
Bootloader UEFI proprio: carica `kernel.elf` dall'ESP, mappa i PT_LOAD,
GOP framebuffer, RSDP ACPI, memory map, ExitBootServices con retry,
boot-info versionata, salto al kernel. Kernel: COM1, validazione
boot-info, accounting RAM, identity screen, panic, halt pulito.
Test: unit host + boot QEMU con marker seriali e screendump + negativi
(kernel assente/corrotto).
Limiti onesti: niente W^X per-segmento (M2), niente Secure Boot,
hardware reale NOT TESTED.

## M2 — Kernel foundation — PIANIFICATO
GDT, IDT, eccezioni/interrupt, PMM, VMM higher-half con W^X/NX, heap
kernel, timer (PIT/APIC), logging strutturato, HAL arch/x86_64.

## M3 — Multitasking — PIANIFICATO
Scheduler, context switch, thread, processi, separazione kernel/user,
syscall native, IPC base, primitive di sincronizzazione.

## M4 — Storage e filesystem — PIANIFICATO
Enumerazione PCI, block device, VirtIO block, VFS, TushiFS v1
(superblock, allocazione, directory, permessi, integrity check),
operazioni file persistenti testate in QEMU.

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
