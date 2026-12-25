# Changelog — Tushi OS NEXT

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
