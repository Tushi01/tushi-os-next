#!/bin/sh
# Boot the ESP image in QEMU with OVMF. Serial goes to stdio; the kernel
# halts after the identity screen, so exit QEMU with Ctrl-A X.
# Usage: run-qemu.sh [esp.img] [virtio-disk.img]
set -eu
IMG=${1:-build/esp.img}
DISK=${2:-}
OVMF_CODE=${OVMF_CODE:-/usr/share/OVMF/OVMF_CODE_4M.fd}
OVMF_VARS_SRC=${OVMF_VARS:-/usr/share/OVMF/OVMF_VARS_4M.fd}
# Fall back to the non-4M names on older ovmf packages.
[ -f "$OVMF_CODE" ] || OVMF_CODE=/usr/share/OVMF/OVMF_CODE.fd
[ -f "$OVMF_VARS_SRC" ] || OVMF_VARS_SRC=/usr/share/OVMF/OVMF_VARS.fd
mkdir -p build
cp "$OVMF_VARS_SRC" build/OVMF_VARS.fd
set -- -machine q35 -m 256 -cpu qemu64,+rdrand,+rdseed,+smap,+smep \
    -drive if=pflash,format=raw,readonly=on,file="$OVMF_CODE" \
    -drive if=pflash,format=raw,file=build/OVMF_VARS.fd \
    -drive format=raw,file="$IMG" \
    -serial stdio -display none
if [ -n "$DISK" ]; then
    set -- "$@" -drive if=none,format=raw,file="$DISK",id=vd0 \
        -device virtio-blk-pci,drive=vd0
fi
exec qemu-system-x86_64 "$@" 
