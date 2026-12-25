# Tushi OS NEXT 0.1.0-rc1 — release notes (LOCAL candidate)

First release candidate of the M0–M10 roadmap. **Local only**: not
published anywhere. Built and tested in QEMU/OVMF; **real hardware
is NOT TESTED** and Secure Boot is not supported (unsigned
bootloader). Do not install on a disk containing data you care
about: the installer erases its target completely.

## Artifacts (build/release/, SHA256SUMS alongside)

- `tushi-os-next-0.1.0-rc1-gpt.img` — GPT disk image with FAT32
  ESP (BOOTX64.EFI + KERNEL.ELF slot A). Boot it in QEMU/OVMF
  together with the system image below.
- `tushi-os-next-0.1.0-rc1-esp.img` — legacy MBR ESP image
  (development boot image, kept for compatibility).
- `tushi-os-next-0.1.0-rc1-system.img` — TushiFS system disk
  (/bin native apps, Linux/Windows compat test apps, installer
  payloads in /install, update package fixture in /update).

## Try it in a VM

```sh
make            # builds everything
make test       # host + QEMU boot suite (M1-M10)
make release    # artifacts + checksums in build/release/
```

Boot the GPT image plus the system image as a virtio-blk disk in
QEMU with OVMF (see BUILDING.md / scripts/run-qemu.sh), or run
`/bin/installer <disk> --yes <user>` from the live shell onto a
blank virtual disk and reboot from that disk alone.

## What works (proven by make test in QEMU)

Own UEFI bootloader (A/B kernel slots with recovery fallback),
higher-half W^X kernel, preemptive scheduler, ring-3 processes,
native syscalls/IPC, TushiFS persistence, exec from disk, native
SDK + shell, first named Linux ELF and Windows PE apps, native
compositor/desktop with apps, AHCI + VirtIO storage, USB HID
(UHCI), AC97 audio, virtio-net IPv4 (DHCP/DNS/ICMP/UDP/TCP
client), GPT installer, HMAC-verified A/B update with rollback.

## Honest limits

- Compatibility is **named apps only** (see docs/COMPAT-LINUX.md,
  docs/COMPAT-WINDOWS.md). No general Linux/Windows compatibility
  claim is made or implied.
- Update authentication is HMAC-SHA256 with a shared key:
  corruption/tamper detection, **not** a public-key signature.
  The live image carries a published test key + packages as
  fixtures; the installer copies them ONLY with the explicit
  --with-test-update-fixtures flag (boot test). A default install
  ships no known update key. All processes run as uid 0
  (single-user prototype), so this is not yet a security boundary.
- A/B recovery covers missing/corrupt slot ELF; a slot kernel that
  boots then panics/hangs has no trial-boot counter yet. Update
  version is committed at apply time (rollback restores previous).
- TushiFS has no journaling; power-loss consistency NOT TESTED.
- Single CPU (SMP/APIC planned), polling drivers, software
  rendering, heap arena fixed, ESP/GPT tested only under OVMF.
- Build is one-command but not bit-reproducible.
