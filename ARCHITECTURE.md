# Architettura — Tushi OS NEXT

Documento di design. Distingue sempre tra **implementato** (M0/M1) e
**pianificato**: il disegno guarda lontano, i claim no.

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
| HAL arch/x86_64: GDT/IDT/APIC/paging (M2)                     |
+---------------------------------------------------------------+
| Kernel monolitico modulare (C + asm)                          |
+---------------------------------------------------------------+
| Bootloader UEFI proprio -> boot-info versionata (M1, fatto)   |
+---------------------------------------------------------------+
| UEFI firmware (OVMF in QEMU, hardware reale NOT TESTED)       |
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

## Mappa di memoria virtuale (pianificata, M2)

- Kernel higher-half: `0xFFFFFFFF80000000` in su (ultimi 2 GiB),
  text RX, rodata R, data/bss RW + NX. W^X ovunque.
- Physical map (direct map) per PMM/VMM in una finestra dedicata.
- Userspace: `0x0000000000400000`..`0x00007FFFFFFFFFFF`, stack con
  guard page, heap/mmap con permessi espliciti, NX di default.
- In M1 il kernel gira identity-mapped all'indirizzo fisico 1 MiB con
  le page table lasciate da UEFI: limite dichiarato, rimosso in M2.

## Processi e thread (pianificato, M3)

Processo = address space + tabella handle + thread. Thread schedulati
preemptively (priorita' + round-robin inizialmente), context switch in
asm, separazione ring0/ring3, syscall via `syscall`/`sysret`.
SMP: design per-CPU fin da M2 (runqueue per core in M3+); SMP reale
NOT TESTED finche' non gira in QEMU con `-smp`.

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

In M1 di tutto questo esiste solo il disegno e il caricamento ELF64 del
kernel da parte del bootloader. Compatibilita' applicativa: **zero,
dichiarata**.

## Filesystem (pianificato, M4)

VFS sopra: TushiFS nativo (superblock, bitmap blocchi/inode, directory,
permessi, checksum, recovery; journaling dopo la v1 affidabile) e
FAT32 per l'ESP. Block layer con VirtIO-blk prima, AHCI/NVMe dopo.

## Grafica e desktop (pianificato, M7)

Framebuffer GOP + rendering software (M1: solo identity screen dal
kernel). Poi: display server/compositor in userspace, window manager,
input PS/2 poi USB HID, Tushi Desktop originale (dock flottante, top
bar, glass controllato, light/dark). GPU acceleration solo tramite
driver modulari successivi; niente simulazioni web, mai.

## Networking (pianificato, M9)

VirtIO-net/e1000 in QEMU: Ethernet, ARP, IPv4, ICMP, UDP, DHCP; poi
TCP, DNS, socket API. Wi-Fi: architettura a lungo termine.

## Sicurezza

Separazione kernel/user, W^X/NX, validazione input syscall, permessi
file, account e autenticazione (M5+), caricamento eseguibili firmato e
Secure Boot/TPM da investigare (M10). In M1: validazione rigorosa
dell'ELF del kernel e del boot-info; Secure Boot NOT TESTED.

## Rischi architetturali principali

| Rischio | Impatto | Mitigazione |
|---|---|---|
| Compat Win32 completa = anni-uomo (Wine ne e' la prova) | Alto | Sottoinsiemi misurati su app reali, priorita' API fondamentali, niente claim generici |
| Dynamic linking ELF/PE (relocazioni, TLS, versioning) | Alto | Milestone dedicata M6, test con binari reali piccoli prima dei grandi |
| Driver hardware reale (GPU, Wi-Fi, audio) | Alto | QEMU/VirtIO prima, HCL onesta, nessun claim universale |
| SMP corretto (locking, TLB shootdown) | Medio | Design per-CPU da M2, test `-smp` in QEMU prima di dichiararlo |
| QEMU != hardware reale (firmware, ACPI, timing) | Medio | Boot su hardware reale come gate separato, NOT TESTED finche' non avviene |
| Sicurezza del parsing (ELF/PE/FS) | Medio | Validazione con test negativi, fuzzing host della logica pura |
| Scope creep / fake progress | Alto | Milestone incrementali bootabili, etichette oneste, SKIP != PASS |
