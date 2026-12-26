#!/bin/sh
# Secure Boot test (M11): sign BOOTX64.EFI with the OVMF snakeoil
# TEST key (public, passphrase "snakeoil"; authenticates nothing
# in production) and boot it under OVMF with Secure Boot active
# (secboot CODE + snakeoil VARS, SMM on). Positive: signed
# bootloader reaches TUSHI-NEXT-BOOT-OK. Negative: the unsigned
# bootloader is refused by firmware (Access Denied, no BOOT-OK).
#
# Production path (docs/SECURITY.md): sign with your own key via
# sbsign and enroll it (db/MOK via shim or firmware setup), or get
# signed through Microsoft's UEFI CA; never ship the snakeoil key.
#
# Usage: scripts/secure-boot-test.sh [build-dir]
# Exit 0 = both checks pass, 2 = environment lacks Secure Boot
# OVMF/sbsign (caller declares SKIP), 1 = failure.
set -eu
BUILD=${1:-build}
CODE=/usr/share/OVMF/OVMF_CODE_4M.secboot.fd
VARS=/usr/share/OVMF/OVMF_VARS_4M.snakeoil.fd
KEY=/usr/share/ovmf/PkKek-1-snakeoil.key
CERT=/usr/share/ovmf/PkKek-1-snakeoil.pem
for f in "$CODE" "$VARS" "$KEY" "$CERT" "$BUILD/BOOTX64.EFI" \
         "$BUILD/kernel.elf" "$BUILD/kernel.sig"; do
    if [ ! -f "$f" ]; then
        echo "secure-boot-test: missing $f (SKIP)"
        exit 2
    fi
done
command -v sbsign >/dev/null && command -v sbverify >/dev/null || {
    echo "secure-boot-test: sbsigntool missing (SKIP)"
    exit 2
}
command -v qemu-system-x86_64 >/dev/null || {
    echo "secure-boot-test: qemu missing (SKIP)"
    exit 2
}

printf 'snakeoil\n' | sbsign --key "$KEY" --cert "$CERT" \
    --output "$BUILD/BOOTX64-signed.EFI" "$BUILD/BOOTX64.EFI" \
    >/dev/null 2>&1
sbverify --cert "$CERT" "$BUILD/BOOTX64-signed.EFI" >/dev/null
./scripts/make-esp.sh --selftest "$BUILD/esp-sb-signed.img" \
    "$BUILD/BOOTX64-signed.EFI" "$BUILD/kernel.elf" \
    "$BUILD/kernel.sig" >/dev/null
./scripts/make-esp.sh --selftest "$BUILD/esp-sb-unsigned.img" \
    "$BUILD/BOOTX64.EFI" "$BUILD/kernel.elf" \
    "$BUILD/kernel.sig" >/dev/null

boot_sb() {
    img=$1
    log=$2
    vars="$BUILD/OVMF_VARS.sb-$(basename "$img").fd"
    # Review: never let a stale serial log from a previous run
    # satisfy the greps if QEMU fails to start.
    rm -f "$log" "$vars"
    cp "$VARS" "$vars"
    timeout 45 qemu-system-x86_64 -machine q35,smm=on -m 256 \
        -cpu qemu64,+rdrand,+rdseed,+smap,+smep \
        -global driver=cfi.pflash01,property=secure,value=on \
        -drive "if=pflash,format=raw,readonly=on,file=$CODE" \
        -drive "if=pflash,format=raw,file=$vars" \
        -drive "format=raw,file=$img" \
        -display none -no-reboot -serial "file:$log" \
        >/dev/null 2>&1 &
    pid=$!
    # Poll the serial log; kill QEMU as soon as the outcome is known.
    for i in $(seq 1 160); do
        if grep -aq "TUSHI-NEXT-BOOT-OK" "$log" 2>/dev/null; then
            break
        fi
        if grep -aq "Access Denied" "$log" 2>/dev/null; then
            sleep 2
            break
        fi
        kill -0 "$pid" 2>/dev/null || break
        sleep 0.25
    done
    kill "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
}

boot_sb "$BUILD/esp-sb-signed.img" "$BUILD/serial-sb-signed.log"
if grep -aq "TUSHI-NEXT-BOOT-OK" "$BUILD/serial-sb-signed.log" &&
   grep -aq "KERNEL-SIG-OK" "$BUILD/serial-sb-signed.log"; then
    echo "SECURE-BOOT-OK signed bootloader booted"
else
    echo "SECURE-BOOT-FAIL signed bootloader did not boot"
    exit 1
fi

boot_sb "$BUILD/esp-sb-unsigned.img" "$BUILD/serial-sb-unsigned.log"
if ! grep -aq "TUSHI-NEXT-BOOT-OK" "$BUILD/serial-sb-unsigned.log" &&
   grep -aq "Access Denied" "$BUILD/serial-sb-unsigned.log"; then
    echo "SECURE-BOOT-REJECT-OK unsigned bootloader refused"
else
    echo "SECURE-BOOT-FAIL unsigned bootloader not refused"
    exit 1
fi
