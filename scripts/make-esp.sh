#!/bin/sh
# Build a disk image with an MBR partition (type 0xEF = EFI System
# Partition) containing a FAT filesystem with EFI/BOOT/BOOTX64.EFI and
# kernel.elf. Usage: make-esp.sh <image> <BOOTX64.EFI> [kernel.elf]
# Omitting kernel.elf produces the negative-test image on purpose.
set -eu
IMG=$1
EFI=$2
KERNEL=${3:-}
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
echo "ESP image: $IMG"
