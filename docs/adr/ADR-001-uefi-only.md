# ADR-001 — UEFI only, niente BIOS

Decisione: boot esclusivamente UEFI x86-64 (GOP, Simple File System, ACPI via config table). Niente legacy BIOS/CSM.

Motivo: hardware moderno, framebuffer e memory map standard, meno codice legacy da mantenere. Costo: macchine pre-UEFI escluse, accettato.

Stato: implementato in M1 (OVMF/QEMU). Hardware reale NOT TESTED.
