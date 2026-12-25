# Roadmap — Tushi OS NEXT

Stato sincronizzato con la realta' del codice. Etichette: IMPLEMENTATO+
TESTATO / IMPLEMENTATO NON TESTATO / PIANIFICATO / NOT TESTED.
SKIP non conta mai come PASS.

## M0 — Fondazione — IMPLEMENTATO
Struttura repo, coding standard, build clang/lld con un
comando, script QEMU, CI (M11 fase 2: build + host + boot QEMU +
release in job paralleli, run reale in attesa di push),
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

## M9 — Hardware e networking — IMPLEMENTATO + TESTATO (QEMU)
Scelte dichiarate: AHCI SATA (polling DMA, multi-device; NVMe
PIANIFICATO), USB UHCI + HID boot protocol kbd/mouse nello stesso
input subsystem PS/2 (xHCI PIANIFICATO), audio AC97 PCM (WAV capture
analizzata ~440 Hz; HDA PIANIFICATO), virtio-net legacy + stack
nostro Ethernet/ARP/IPv4/ICMP/UDP/DHCP/DNS/TCP client, ACPI base
(RSDP/XSDT/MADT, CPU count dichiarato, niente SMP finto).
Prova di rete contro peer Python su socket netdev (DHCP/ARP/ICMP/
DNS/TCP su Ethernet reale): in questo ambiente host l'egress UDP e'
bloccato dalla sandbox, quindi il DNS proxy slirp e' irraggiungibile
(pcap: ICMP net-unreachable) — dichiarato, non nascosto.
HCL onesta in docs/HARDWARE.md: solo QEMU, hardware reale NOT TESTED.
Marker: ACPI-OK AHCI-OK AHCI-TUSHIFS-OK AHCI-PERSIST-OK USB-HID-OK
AUDIO-OK DHCP-OK PING-OK DNS-OK TCP-OK NET-OK TUSHI-NEXT-M9-OK.

## M10 — Release engineering — IMPLEMENTATO + TESTATO (QEMU)
Immagine GPT con ESP FAT32 (build/tushi-gpt.img, boot verificato
dall'immagine), installer ring-3 su disco virtuale (GPT ESP+TushiFS,
utente/config, conferma --yes, rifiuta disco root), reboot dal disco
installato senza live con desktop e /home/<user>, update A/B slot
kernel con pacchetto SHA-256+HMAC (NON firma crittografica asimmetrica:
chiave test pubblicata, vedi release notes), update corrotto rifiutato,
rollback e recovery bootloader (slot corrotto -> altro slot,
RECOVERY-OK) provati. Release candidate locale 0.1.0-rc1 in
build/release/ con SHA256SUMS; nessuna pubblicazione GitHub.
Marker: INSTALL-OK UPDATE-OK UPDATE-REJECTED ROLLBACK-OK RECOVERY-OK
INSTALLED-USER-OK. Screenshot docs/m10-desktop.png.
ISO ibrida: NON prodotta (formato dichiarato = immagine GPT raw).

## M11 — Stabilizzazione e sicurezza
Fase 1 audit (docs/M11-AUDIT.md), fase 2 CI completa. Fase 3
sicurezza IMPLEMENTATA + TESTATA (QEMU): multiuser uid/gid 1000 +
capability, root solo serviced dichiarato, FB claim per capability
non per nome (ADR-010); self-test M3-M6/M9 solo dietro gate
live/test, installer senza fixture ostili; update v2 firmato
Ed25519 nostro (RFC 8032) con HMAC v1 rifiutato, firma detached
kernel verificata dal bootloader, trial boot con contatore
persistito, conferma a desktop su e rollback automatico dopo 3
tentativi (ADR-011); Secure Boot provato in OVMF con chiavi TEST
snakeoil (firmato boota, non firmato rifiutato). Chiave update e
Secure Boot di produzione: provisioning documentato in
SECURITY.md, NON fatto. Login/password, SMAP/SMEP, KASLR/ASLR:
non fatti, dichiarati.

Fase 4 hardware + parte fase 6 IMPLEMENTATE + TESTATE (QEMU):
APIC LAPIC+IOAPIC da MADT con timer calibrato e fallback PIC+PIT
dichiarato (\NOAPIC), SMP con AP via INIT/SIPI (timer per-CPU, IPI
ping, work-queue, TLB shootdown; scheduler/processi ancora solo
BSP, dichiarato — ADR-012), GOP multi-risoluzione 1024x768 /
1280x800 / 1920x1080 via \video.cfg con input scalato, report
hardware (hwinfo/HWREPORT-OK), NVMe polling completo (admin+IO
queue, TushiFS, persistenza due-boot), desktop che sopravvive a
un client che crasha (test permanente). Piano primo boot reale:
docs/REAL-HARDWARE-PLAN.md. Hardware reale NOT TESTED.

Fase 5 compat + chiusura fase 6 IMPLEMENTATE + TESTATE (QEMU,
ADR-013): Linux pipe/segnali/fork eager/clone thread+futex/
getdents64/mprotect reali e dynamic ELF con ld-tushi nostro
(linux-posix 67 check, linux-dynamic; musl/glibc NOT TESTED,
socket Linux ed execve ENOSYS dichiarati); Windows registry DLL
ricorsivo con DllMain/TLS directory+callback/LoadLibrary refcount,
CreateThread, user32 nostra con finestra vera nel compositor
(win-posix, win-gui; SEH non implementato dichiarato). SDK grafica
documentata in docs/SDK.md con esempi veri, performance compositor
dichiarata da misura QEMU/TCG, desktop reliability riverificata
(crash client + BYE pulito). Matrici solo app nominate:
docs/COMPAT-LINUX.md, docs/COMPAT-WINDOWS.md.

## M12 — Linux Foundation (Linux-first) — IMPLEMENTATO + TESTATO (QEMU)
Fix regressione CI shell session (run 51831626310, driver
marker-driven, assert invariati). execve vera con rollback/
CLOEXEC/de-exec, cwd per-processo + dirfd reali, rename,
truncate/ftruncate, fsync/fdatasync, umask+mode, statx,
readlink EINVAL, waitid, prctl minimo, arch_prctl GS,
madvise DONTNEED, mremap. App nominata linux-m12 (exit 13) +
host test path/rename. Docs: LINUX_COMPATIBILITY_STATUS,
LINUX_SYSCALL_STATUS, LINUX_RUNTIME, LINUX_APPLICATION_MATRIX,
DEVELOPMENT_STATUS. MAP_SHARED/socket/symlink dichiarati non
fatti.

## M13 — Linux Runtime musl (Linux-first) — IMPLEMENTATO + TESTATO (QEMU)
musl vera statica (7 app nominate) e dinamica via ld-musl reale
(4 app + static-PIE, libreria propria, dlopen, TLS), PT_INTERP
generalizzato con negativi provati, MAP_FIXED/NOREPLACE,
CLONE_FILES condivisa, clone posix_spawn, prlimit set,
affinity/robust/membarrier onesti. Toolchain musl-tools in CI,
nessun blob nel repo. glibc solo audit, NOT TESTED.
Baseline host 963, boot 162.

## Oltre M13 (non fatto, dichiarato)
Hardware reale con Tushi (boot su ASUS/Acer, HCL vera),
compatibilita' app terze Linux/Windows oltre le app nominate,
scheduler multi-core (runqueue per-CPU), xHCI/HDA, journaling
TushiFS, provisioning chiavi di produzione, login.
