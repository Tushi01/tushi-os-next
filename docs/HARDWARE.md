# Hardware compatibility list (HCL)

Honest scope: everything below is proven **only in QEMU (q35 +
OVMF)** by `make test`, except the one real-hardware row at the
bottom: first boot on ASUS X541U from USB (2026-12-26, photo:
identity screen, RAM 7962 MiB, TASKS 2, TICKS 56 — static
screen, the counter is frozen in the drawing and does not prove
a live timer). That proves UEFI bootloader + kernel start + GOP
framebuffer + RAM map on that machine only; desktop from USB,
xHCI/USB mass-storage, input and storage on real hardware are
**NOT TESTED**.

| Device | Driver | Status | Proof |
|---|---|---|---|
| UEFI GOP framebuffer | bootloader + kernel fb | IMPLEMENTED+TESTED (QEMU) | screendump pixel checks at 1024x768, 1280x800, 1920x1080 (`\\video.cfg` SetMode, M11 fase 4/6) |
| COM1 serial | drivers/serial.c | IMPLEMENTED+TESTED | all boot markers |
| PS/2 keyboard/mouse (i8042) | drivers/ps2.c | IMPLEMENTED+TESTED (QEMU) | GUI scenario input injection |
| PCI (legacy config) | drivers/pci.c | IMPLEMENTED+TESTED (QEMU) | PCI-OK, host decode tests |
| VirtIO block (legacy/transitional) | drivers/virtio_blk.c | IMPLEMENTED+TESTED (QEMU) | persistence two-boot |
| AHCI SATA (polling, DMA) | drivers/ahci.c | IMPLEMENTED+TESTED (QEMU ich9-ahci) | AHCI-OK, AHCI-PERSIST-OK, AHCI-TUSHIFS-OK; registered in VFS disk registry (installer target), root-from-AHCI NOT TESTED |
| NVMe (polling, admin+IO queue) | drivers/nvme.c | IMPLEMENTED+TESTED (QEMU `-device nvme`) | NVME-OK, NVME-TUSHIFS-OK, NVME-PERSIST-OK two-boot; namespace 1, 512-byte LBA only, registered in VFS disk registry, never auto-formatted, root-from-NVMe NOT TESTED |
| USB UHCI + HID boot keyboard/mouse | drivers/uhci.c | IMPLEMENTED+TESTED (QEMU piix3-usb-uhci) | USB-HID-OK, injected sendkey/mouse reports |
| USB xHCI/EHCI/OHCI, mass storage | — | PLANNED | UHCI boot-HID only |
| AC97 audio (PCM out) | drivers/ac97.c | IMPLEMENTED+TESTED (QEMU) | AUDIO-OK + WAV capture analysis ~440 Hz |
| Intel HDA | — | PLANNED | AC97 chosen |
| VirtIO net (legacy) + IPv4 stack | drivers/virtio_net.c, kernel/net.c | IMPLEMENTED+TESTED (QEMU socket netdev + Python peer; slirp DHCP/ping also seen, its DNS proxy unreachable in this sandbox: UDP egress blocked, pcap-verified) | DHCP-OK, PING-OK, DNS-OK, TCP-OK, NET-OK |
| e1000 / RTL8139 | — | PLANNED | virtio-net chosen |
| ACPI table discovery (MADT/HPET/MCFG/FADT) | kernel/acpi.c | IMPLEMENTED+TESTED (QEMU/OVMF) | ACPI-OK, host synthetic-table tests |
| APIC (LAPIC+IOAPIC from MADT) | arch/x86_64/apic.c | IMPLEMENTED+TESTED (QEMU) | APIC-OK, LAPIC timer calibrated vs PIT, legacy IRQ0-15 routed via IOAPIC with MADT overrides; PIC+PIT fallback declared (`APIC-FALLBACK`, forced by `\\NOAPIC`), x2APIC mode falls back |
| SMP (AP bring-up) | kernel/smp.c, arch/x86_64/ap_trampoline.S | IMPLEMENTED+TESTED (QEMU `-smp 4`) | SMP-OK cpus=4: INIT/SIPI, per-CPU GDT/TSS/LAPIC timer counters advancing, IPI ping, work-queue jobs, TLB shootdown. Scheduler/processes still run on the BSP only (declared partial: no multi-core scheduling yet), `-smp 1` boot stays green |
| GPU acceleration | — | PLANNED | software rendering on GOP fb |
| Secure Boot | scripts/secure-boot-test.sh | IMPLEMENTED+TESTED (QEMU/OVMF, test key) | signed bootloader boots, unsigned refused (M11 fase 3); production key/MOK enrollment on real hardware NOT TESTED |
| Hardware report (CPU/RAM/ACPI/PCI+driver) | kernel/hwinfo.c, shell `hwinfo` | IMPLEMENTED+TESTED (QEMU) | HWREPORT/HWREPORT-OK at boot and from shell |
| Real hardware: ASUS X541U (USB boot) | bootloader + kernel + GOP | **TESTED (limited)** | 2026-12-26 photo: identity screen, RAM 7962 MiB; desktop/xHCI/input/storage on real hardware NOT TESTED; any other machine NOT TESTED |
| Wi-Fi, Bluetooth, printers, etc. | — | PLANNED | — |

Networking stack scope (M17): Ethernet, ARP, IPv4 (no
fragmentation reassembly), ICMP echo, UDP, DHCP client, DNS A
queries, persistent external TCP client (max 8 connections) and
UDP endpoints (max 8) over virtio-net, plus full local loopback
TCP/UDP between processes (listen/accept local). TLS 1.3 is
userspace (mbedTLS + curl HTTPS, verified only against the
local harness peer; real Internet egress NOT TESTED). No IPv6,
no external TCP listen: bind to the external IP + listen is
refused EOPNOTSUPP, and — known limit — listen on wildcard
0.0.0.0 succeeds but is silently unreachable from outside
(local connects only; no wire endpoint for TCP listeners).
Declared, not hidden.

Storage scope: VirtIO-blk, AHCI and NVMe are polling, one request
at a time, bounce-buffer DMA; no disk IRQ is routed (declared).
Correctness over throughput. xHCI stays PLANNED (M11 fase 4 chose
NVMe as the one complete new storage driver).

Boot behaviour: the destructive/network M9 self-test runs only on
mkimage-built live/test disks carrying /etc/m9-selftest. Installed
systems never run it; they init USB HID + network (DHCP) for the
desktop and the init loop polls both. The desktop/shell run as
uid 1000 with a root-only syscall boundary (M11 fase 3).
