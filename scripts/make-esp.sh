#!/bin/sh
# Build a disk image with an MBR partition (type 0xEF = EFI System
# Partition) containing a FAT filesystem with EFI/BOOT/BOOTX64.EFI and
# kernel.elf. Usage: make-esp.sh [--selftest] <image> <BOOTX64.EFI>
# [kernel.elf]
# Omitting kernel.elf produces the negative-test image on purpose.
# --selftest adds \SELFTEST: live/test image gate for the kernel
# self-tests (M11 F4). Never put it on an installed ESP.
set -eu
SELFTEST=0
if [ "${1:-}" = "--selftest" ]; then
    SELFTEST=1
    shift
fi
IMG=$1
EFI=$2
KERNEL=${3:-}
KERNEL_SIG=${4:-}
OFFSET=1048576 # partition starts at 1 MiB (LBA 2048)
rm -f "$IMG"
dd if=/dev/zero of="$IMG" bs=1M count=64 status=none
# MBR partition table entry 1: bootable, type 0xEF, LBA 2048, 63 MiB.
python3 - "$IMG" <<'EOF'
import struct, sys
with open(sys.argv[1], "r+b") as f:
    f.seek(446)
    # status, CHS first (dummy), type, CHS last (dummy), LBA start, sectors
    f.write(struct.pack("<B3sB3sII", 0x80, b"\x00\x02\x00", 0xEF,
                        b"\xfe\xff\xff", 2048, 63 * 2048))
    f.seek(510)
    f.write(b"\x55\xaa")
EOF
mformat -i "$IMG@@$OFFSET" -F ::
mmd -i "$IMG@@$OFFSET" ::/EFI
mmd -i "$IMG@@$OFFSET" ::/EFI/BOOT
mcopy -i "$IMG@@$OFFSET" "$EFI" ::/EFI/BOOT/BOOTX64.EFI
if [ -n "$KERNEL" ]; then
    mcopy -i "$IMG@@$OFFSET" "$KERNEL" ::/kernel.elf
fi
if [ -n "$KERNEL_SIG" ]; then
    mcopy -i "$IMG@@$OFFSET" "$KERNEL_SIG" ::/kernel.sig
fi
if [ "$SELFTEST" = 1 ]; then
    printf '1\n' > "$IMG.selftest"
    mcopy -i "$IMG@@$OFFSET" "$IMG.selftest" ::/SELFTEST
    rm -f "$IMG.selftest"
fi
echo "ESP image: $IMG"
