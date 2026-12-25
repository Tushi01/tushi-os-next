# ADR-005 — Boot protocol proprio versionato

Decisione: il bootloader passa al kernel una `tushi_boot_info` versionata (magic + versione + struct_size) con framebuffer, memory map, RSDP, base/size kernel e stack; entry System V AMD64, RDI = puntatore.

Motivo: contratto esplicito e evolvibile tra bootloader e kernel, testabile su host. Versioni incompatibili vengono rifiutate dal kernel con panic controllato.

Stato: implementato in M1 (versione 1).
