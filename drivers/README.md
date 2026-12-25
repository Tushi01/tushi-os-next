# drivers/

Stato: **IMPLEMENTATO + TESTATO** in QEMU (M2-M9) — `serial.c` COM1,
`ps2.c` i8042 IRQ1/12, `pci.c` legacy, `virtio_blk.c`/`virtio_net.c`
legacy polling, `ahci.c` SATA polling DMA, `uhci.c` USB HID boot
protocol, `ac97.c` PCM out. Pianificati: NVMe, xHCI, HDA, e1000, GPU.
Hardware reale NOT TESTED: vedi `docs/HARDWARE.md`.

Vedi `ROADMAP.md` e `ARCHITECTURE.md` nella root del repo.
