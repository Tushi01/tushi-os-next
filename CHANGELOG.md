# Changelog — Tushi OS NEXT

## M2 — Kernel foundation (2026-12-25)
- Kernel higher-half a 0xFFFFFFFF80000000 (mcmodel=kernel) caricato
  fisicamente a 1 MiB, trampoline entry, page table proprie: direct
  map RAM, framebuffer con PAT write-combining, heap 1 MiB, stack con
  guard page, W^X per segmento con EFER.NXE e CR0.WP (ADR-006).
- GDT/TSS/IST1, IDT ed eccezioni 0-31 con dump registri, PMM bitmap,
  VMM 4 livelli, heap kmalloc/kfree con coalescing, PIC 8259
  rimappato, PIT 100 Hz, logging strutturato, HAL arch/x86_64,
  driver seriale COM1.
- Test: host 72/0/0, boot QEMU 35/0/0 incl. 5 fault indotti
  (unmapped/RO/NX/div0/guard), RAM 128/256/512 MiB, negativi M1
  invariati. Screenshot docs/m2-boot.png.
- APIC/SMP e user space restano fuori da M2 (docs/MEMORY.md,
  docs/INTERRUPTS.md).

## M1 — Primo boot (2026-12-25)
- Bootloader UEFI x86-64 proprio (BOOTX64.EFI): Simple File System,
  loader ELF64 con validazione, GOP, RSDP ACPI, memory map,
  ExitBootServices con retry, boot-info versionata, error path
  controllato con marker seriali.
- Kernel freestanding: entry asm, COM1, validazione boot-info,
  accounting RAM, identity screen su framebuffer, panic handler.
- ESP FAT via mtools; boot test QEMU con marker, screendump e
  test negativi; unit test host.

## M0 — Fondazione (2026-12-25)
- Struttura repo, docs (architettura, roadmap, building, testing,
  security, contributing), ADR-001..005, Makefile, script QEMU, CI.
