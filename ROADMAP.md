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
Limiti: niente journaling, permessi enforced da M5, niente
AHCI/NVMe/USB, hardware reale NOT TESTED.

## M5 — Userspace e fondamenta compat — IMPLEMENTATO + TESTATO
Exec da TushiFS (ELF64 nativo con nota Tushi / Linux / PE32+,
personality per-processo ADR-008), argv/envp/auxv SysV, spawn/wait/
mmap/munmap/ticks/chmod/mkdir/unlink/getuid/setuid, stdin seriale
bloccante IRQ4, permessi single-owner other-bit enforced, SDK
nativa (crt0/libtushi/linker script), shell ring 3 da disco
(interattiva + --selftest), mkimage host per popolare il disco,
parser ELF/PE puri con host test ostili, PEB/TEB con GS base.
Screenshot docs/m5-boot.png, dettagli docs/USERSPACE.md.
Limiti: dynamic linking rifiutato (NOT TESTED), un thread/processo,
niente segnali/fork, heap kernel arena 1 MiB.

## M6 — Prime app Linux e Windows reali — IMPLEMENTATO + TESTATO
Layer syscall Linux x86-64 (read/write/openat/close/brk/mmap/
munmap/clock_gettime/uname/getpid/getrandom/exit_group testate da
linux_hello statico nostdlib; ENOSYS onesto altrove) e PE32+
console win_hello con la nostra kernel32.dll (import resolution,
IAT patching, relocazioni DIR64 provate a base forzata, PEB/TEB,
heap/VirtualAlloc/file). Tabelle verificate docs/COMPAT-LINUX.md
e docs/COMPAT-WINDOWS.md; screenshot docs/m6-boot.png.
Limiti dichiarati: nessuna app di terzi, niente libc/CRT veri,
dynamic linking/DllMain/SEH/TLS/thread NOT TESTED, getrandom non
crittografico, futex minimo single-thread.

## M7 — Grafica e desktop — IMPLEMENTATO + TESTATO
Display server/compositor ring 3 (il kernel fornisce solo FB claim
esclusivo, input PS/2 IRQ1/IRQ12 e shm refcountata via syscall),
libreria grafica SDK pura host-testata (blending, rounded rect AA,
gradienti, testo nostro), WM con drag/resize/snap/Alt+Tab, Tushi
Desktop (wallpaper firma, top bar con orologio RTC, dock flottante
glass, toast, light/dark persistito). Dettagli docs/DESKTOP.md,
screenshot docs/m7-desktop.png.
Limiti: solo PS/2, rendering software, istanza singola per app,
niente force-kill, hardware reale/GPU/USB HID NOT TESTED.

## M8 — Applicazioni native — IMPLEMENTATO + TESTATO
Welcome, Explorer (TushiFS vero), Terminal (shell in finestra),
Text (salva su TushiFS, persistenza verificata al reboot),
Calculator (7x6=42 assertito), Task Manager (proc_list reale),
Settings (tema persistito e riletto). Screenshot
docs/m8-desktop.png. Store/Browser/Media PIANIFICATO, non finti.

## M9 — Hardware e networking — PIANIFICATO
AHCI/NVMe, USB HID, audio, stack di rete (Ethernet/ARP/IPv4/ICMP/UDP/
DHCP, poi TCP/DNS), test su hardware reale con HCL onesta.

## M10 — Release engineering — PIANIFICATO
Installer, ISO/USB bootabile, update firmati con rollback, recovery,
documentazione di release, suite di release.
