# Hardware compatibility list (HCL)

Honest scope: everything below is proven **only in QEMU (q35 +
OVMF)** by `make test`. Real hardware is **NOT TESTED** — no claim
in this file applies to a physical machine until Tushi boots it
there and reports back.

| Device | Driver | Status | Proof |
|---|---|---|---|
| UEFI GOP framebuffer | bootloader + kernel fb | IMPLEMENTED+TESTED (QEMU) | screendump pixel checks |
| COM1 serial | drivers/serial.c | IMPLEMENTED+TESTED | all boot markers |
| PS/2 keyboard/mouse (i8042) | drivers/ps2.c | IMPLEMENTED+TESTED (QEMU) | GUI scenario input injection |
| PCI (legacy config) | drivers/pci.c | IMPLEMENTED+TESTED (QEMU) | PCI-OK, host decode tests |
| VirtIO block (legacy/transitional) | drivers/virtio_blk.c | IMPLEMENTED+TESTED (QEMU) | persistence two-boot |
| AHCI SATA (polling, DMA) | drivers/ahci.c | IMPLEMENTED+TESTED (QEMU ich9-ahci) | AHCI-OK, AHCI-PERSIST-OK, AHCI-TUSHIFS-OK; registered in VFS disk registry (installer target), root-from-AHCI NOT TESTED |
| NVMe | — | PLANNED (not implemented) | AHCI chosen as the one complete M9 storage driver |
| USB UHCI + HID boot keyboard/mouse | drivers/uhci.c | IMPLEMENTED+TESTED (QEMU piix3-usb-uhci) | USB-HID-OK, injected sendkey/mouse reports |
| USB xHCI/EHCI/OHCI, mass storage | — | PLANNED | UHCI boot-HID only |
| AC97 audio (PCM out) | drivers/ac97.c | IMPLEMENTED+TESTED (QEMU) | AUDIO-OK + WAV capture analysis ~440 Hz |
| Intel HDA | — | PLANNED | AC97 chosen |
| VirtIO net (legacy) + IPv4 stack | drivers/virtio_net.c, kernel/net.c | IMPLEMENTED+TESTED (QEMU socket netdev + Python peer; slirp DHCP/ping also seen, its DNS proxy unreachable in this sandbox: UDP egress blocked, pcap-verified) | DHCP-OK, PING-OK, DNS-OK, TCP-OK, NET-OK |
| e1000 / RTL8139 | — | PLANNED | virtio-net chosen |
| ACPI table discovery (MADT/HPET/MCFG/FADT) | kernel/acpi.c | IMPLEMENTED+TESTED (QEMU/OVMF) | ACPI-OK, host synthetic-table tests |
| SMP / APIC | — | NOT TESTED / PLANNED | single CPU, PIC+PIT |
| GPU acceleration | — | PLANNED | software rendering on GOP fb |
| Secure Boot | — | NOT TESTED | bootloader unsigned |
| Real hardware (any) | — | **NOT TESTED** | QEMU only so far |
| Wi-Fi, Bluetooth, printers, etc. | — | PLANNED | — |

Networking stack scope: Ethernet, ARP, IPv4 (no fragmentation
reassembly), ICMP echo, UDP, DHCP client, DNS A queries, TCP
client (single connection at a time in the self-test path).
No IPv6, no TLS, no TCP server API yet — declared, not hidden.

Storage scope: VirtIO-blk and AHCI are polling, one request at a
time, bounce-buffer DMA. Correctness over throughput.

Boot behaviour: the destructive/network M9 self-test runs only on
mkimage-built live/test disks carrying /etc/m9-selftest. Installed
systems never run it; they init USB HID + network (DHCP) for the
desktop and the init loop polls both. All processes currently run
as uid 0 (single-user prototype): root-only syscalls are not a
security boundary yet, declared.
