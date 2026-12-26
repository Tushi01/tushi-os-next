# Architettura — Tushi OS NEXT

Documento di design. Stato attuale (post-audit 2026-12-26):
M0-M20 implementate/testate in QEMU per le app nominate (prove in
TESTING.md, baseline host 1103/boot 197, tabella
docs/DEVELOPMENT_STATUS.md); APIC/SMP parziale testato in QEMU
(scheduler solo BSP), Secure Boot provato in OVMF con chiavi
TEST (produzione NOT TESTED), hardware reale TESTED limitato
(ASUS X541U: boot UEFI/kernel/GOP/RAM; desktop/xHCI/input/
storage NOT TESTED), compatibilita' generica Linux/Windows
mai dichiarata (solo app nominate). Le sezioni per milestone
sotto conservano il disegno originale con lo stato aggiornato
in testa a ciascuna; dove una sezione storica contraddice
questo banner, vale il banner.

## Componenti

```
+---------------------------------------------------------------+
| Apps native        | App Windows (PE)  | App Linux (ELF)      |
| (SDK Tushi)        | Win32 layer       | POSIX/syscall layer  |
+--------------------+-------------------+----------------------+
| Tushi Desktop / compositor / graphics (userspace, M7)         |
+---------------------------------------------------------------+
| Native API + object/handle model (M3/M5)                      |
| VFS -> TushiFS / FAT32(ESP) (M4)   Networking (M9)            |
| Process/thread, scheduler, IPC, VM (M2/M3)                    |
| Driver: serial, PS/2, PCI, VirtIO, AHCI, NVMe, USB (M4/M9)    |
| HAL arch/x86_64: GDT/IDT/PIC/paging (M2; APIC/SMP dopo)      |
+---------------------------------------------------------------+
| Kernel monolitico modulare (C + asm)                          |
+---------------------------------------------------------------+
| Bootloader UEFI proprio -> boot-info versionata (M1, fatto)   |
+---------------------------------------------------------------+
| UEFI firmware (OVMF in QEMU; ASUS X541U boot TESTED limitato) |
+---------------------------------------------------------------+
```

Kernel monolitico modulare (ADR-002): driver in kernel space all'inizio
per velocita' di sviluppo, interfacce interne definite in modo da poter
spostare servizi in userspace in seguito. Codice arch-specifico isolato
in `arch/x86_64/` (HAL); il resto del kernel e' portabile in linea di
principio, anche se x86-64 e' l'unico target.

## Boot flow (M1, implementato)

1. Firmware UEFI carica `EFI/BOOT/BOOTX64.EFI` dall'ESP FAT.
2. Il bootloader apre Simple File System sul device di boot, legge
   `\kernel.elf`, valida ELF64 x86-64, alloca le pagine all'indirizzo
   fisico dei PT_LOAD e copia i segmenti (BSS azzerata).
3. Raccoglie GOP framebuffer, RSDP ACPI (config table, 2.0 preferita),
   alloca stack kernel 64 KiB e buffer memory map.
4. `GetMemoryMap` + `ExitBootServices` con retry su map key stantia.
5. Salta all'entry del kernel con RDI = `tushi_boot_info*` (magic,
   versione, framebuffer, memory map, RSDP, base/size kernel, stack).
6. Il kernel valida magic/versione, inizializza COM1, contabilizza la
   RAM, disegna l'identity screen, emette i marker seriali e si ferma
   in halt pulito.

Errori (kernel assente/corrotto, allocazioni fallite): messaggio su
console UEFI e COM1 (`TUSHI-NEXT-ERROR <codice>`), halt controllato,
mai salti nel vuoto. Recovery: correggere l'ESP e riavviare; in futuro
(M10) recovery environment dedicato. Dettagli: `docs/BOOT.md`.

## M2 — Fondamenta kernel (implementato + testato)

Decisione di layout in ADR-006; dettagli in `docs/MEMORY.md` e
`docs/INTERRUPTS.md`. Prove registrate in TESTING.md (host + boot QEMU + fault indotti).

- **Layout VA higher-half**: kernel linkato a `0xFFFFFFFF80000000`
  (ultimi 2 GiB, `mcmodel=kernel`), caricato fisicamente a 1 MiB con
  entry tradotta VA->PA dai PT_LOAD; direct map RAM fisica a
  `0xFFFF800000000000` (pagine 2 MiB), framebuffer a
  `0xFFFF900000000000` (2 MiB, PAT write-combining programmato,
  performance non misurata), heap kernel a `0xFFFFA00000000000`
  (arena fissa 1 MiB in M2), stack kernel+IST a VA dedicati con guard
  page non mappata sotto. Identita' temporanea solo per la
  transizione CR3, rimossa prima del marker `M2-OK`.
- **Protezioni**: W^X per segmento (text RX, rodata R+NX, data/bss
  RW+NX), `EFER.NXE` e `CR0.WP` attivi.
- **Memoria**: PMM bitmap dalla memory map UEFI (esclusioni
  esplicite, doppio free rilevato), VMM proprio a 4 livelli
  (unmap+invlpg; tabelle intermedie non liberate = limite
  dichiarato), heap `kmalloc`/`kfree` free-list con coalescing.
  Niente swap, niente user space fino a M3.
- **Interrupt**: GDT propria (segmenti user preparati, non usati),
  TSS con IST1 per double fault, IDT stub eccezioni 0-31 con dump
  registri e #BP riprendibile, PIC 8259 rimappato, PIT 100 Hz
  tick (sleep con lo scheduler M3). APIC/SMP rimandati oltre M2,
  ADR-006): nessun claim SMP.
- **HAL `arch/x86_64/`**: GDT/IDT, paging, PIC/PIT e primitive CPU
  isolate dietro la HAL (ADR-002); il resto del kernel (PMM, heap,
  logging) resta portabile in linea di principio.
- **Logging strutturato**: messaggi kernel con livello e contesto su
  COM1 (e framebuffer dove ha senso), inclusi dump di eccezione con
  registri e, per #PF, CR2/error code decodificati: i marker seriali
  restano la base degli assert nei boot test.
- Userspace (da M3): `0x0000000000400000`..`0x00007FFFFFFFFFFF`,
  stack con guard page, heap/mmap con permessi espliciti, NX di
  default. In M2 la meta' bassa resta non mappata.
- In M1 il kernel gira identity-mapped all'indirizzo fisico 1 MiB con
  le page table lasciate da UEFI: limite dichiarato, che M2 rimuove.

## Processi e thread (M3, implementato + testato in QEMU)

Processo = address space + tabella handle + thread. Thread schedulati
preemptively (priorita' + round-robin inizialmente), context switch in
asm, separazione ring0/ring3, syscall via `syscall`/`sysret`.
SMP: APIC (LAPIC+IOAPIC) e AP bring-up implementati e testati
in QEMU (`-smp 4`: INIT/SIPI, timer per-CPU, IPI, work-queue,
TLB shootdown); scheduler e processi girano ancora solo sul
BSP (single-core effettivo dichiarato), runqueue per core
pianificata.

## Compatibilita' first (ADR-003) — design, non claim

La compatibilita' Windows/Linux condiziona il disegno da subito:

- **Object/handle model** nativo simile in spirito a quello NT (handle
  opachi, oggetti con refcount e permessi): rende naturale mappare
  HANDLE Win32 e, sopra, file descriptor POSIX.
- **VFS** con path, permessi e operazioni che coprono sia la semantica
  POSIX (inode, fd, pipe) sia quella Win32 (share mode, attributi).
- **Loader** unico con backend ELF64 e PE32+ (M5); dynamic linking
  (ld.so / DLL) e' il pezzo piu' costoso e arriva per gradi (M6).
- **Syscall ABI nativa** stabile e versionata; i layer Linux/Windows
  traducono verso le primitive native, non viceversa.
- Suite di compatibilita' dedicate con applicazioni reali; copertura
  API documentata voce per voce. Nessun claim senza evidenza.

Stato attuale (M20): personality nativa/Linux/Windows all'exec;
lato Linux dynamic linking vero (ld-musl/ld-linux), musl/glibc
veri e app di terzi nominate eseguite in QEMU (BusyBox, Lua,
SQLite, CPython, git, curl HTTPS vs peer locale, cairo,
libwayland; Internet reale NOT TESTED). Tabelle verificate:
docs/COMPAT-LINUX.md, docs/COMPAT-WINDOWS.md,
docs/LINUX_APPLICATION_MATRIX.md.

## Filesystem (M4, implementato + testato in QEMU)

VFS sopra TushiFS v1 (superblock CRC32, bitmap, inode con checksum,
directory, permessi enforced da M5, fsck-lite al mount, timestamp
veri; niente journaling/hardlink, file max 4,047 MiB) e FAT32 per
l'ESP. Block layer VirtIO-blk + AHCI + NVMe (polling, QEMU).
Dettagli docs/STORAGE.md.

## Grafica e desktop (M7+M8, implementato)

Display server/compositor ring 3 con surface shm per client; il
kernel fornisce solo FB claim esclusivo, coda input PS/2
(IRQ1/IRQ12) e shm refcountata via syscall (kernel/display.c).
Window manager con drag/resize/snap, Tushi Desktop originale
(dock flottante glass, top bar con orologio RTC, light/dark
persistito) e app native M8. Dettagli docs/DESKTOP.md. USB HID UHCI da M9; GPU acceleration pianificata, niente simulazioni web, mai.

## Networking (M9, implementato)

VirtIO-net legacy in QEMU + stack nostro: Ethernet, ARP, IPv4,
ICMP echo, UDP, DHCP client, DNS A, TCP/UDP esterni persistenti
(max 8+8 endpoint) e socket API generale AF_UNIX/AF_INET con
loopback completo (M16/M17); TLS userspace mbedTLS/curl HTTPS
solo vs peer harness locale, Internet reale NOT TESTED, listen
TCP esterno assente (IP esterno EOPNOTSUPP; wildcard 0.0.0.0
riesce ma irraggiungibile dall'esterno in silenzio, limite noto).
e1000/RTL8139 e Wi-Fi: pianificati.

## Sicurezza

Separazione kernel/user, W^X/NX, validazione input syscall,
permessi owner/group/other, sessione uid/gid 1000 con capability
e root solo servizi dichiarati (ADR-010), update/kernel firmati
Ed25519 con trial boot e rollback automatico (ADR-011), Secure
Boot provato in OVMF con chiavi TEST. Login/password e chiave
di produzione restano NOT TESTED/dichiarati; hardware reale
TESTED limitato al boot ASUS X541U (desktop/xHCI/input/storage
NOT TESTED): vedi SECURITY.md, docs/HARDWARE.md.

## Rischi architetturali principali

| Rischio | Impatto | Mitigazione |
|---|---|---|
| Compat Win32 completa = anni-uomo (Wine ne e' la prova) | Alto | Sottoinsiemi misurati su app reali, priorita' API fondamentali, niente claim generici |
| Dynamic linking ELF/PE (relocazioni, TLS, versioning) | Alto | Milestone dedicata M6, test con binari reali piccoli prima dei grandi |
| Driver hardware reale (GPU, Wi-Fi, audio) | Alto | QEMU/VirtIO prima, HCL onesta, nessun claim universale |
| SMP corretto (locking, TLB shootdown) | Medio | AP bring-up+shootdown testati QEMU `-smp 4`; scheduler solo BSP: user code sugli AP + modello lock dichiarato prima di dichiararlo |
| QEMU != hardware reale (firmware, ACPI, timing) | Medio | Primo boot ASUS X541U TESTED limitato (UEFI/kernel/GOP/RAM); desktop da USB/xHCI/input/storage restano gate separato NOT TESTED |
| Sicurezza del parsing (ELF/PE/FS) | Medio | Validazione con test negativi, fuzzing host della logica pura |
| Scope creep / fake progress | Alto | Milestone incrementali bootabili, etichette oneste, SKIP != PASS |
