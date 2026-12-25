#!/usr/bin/env python3
"""Build a GPT disk image with an EFI System Partition (M10).

Layout (512-byte sectors, partitions 1 MiB-aligned):

    LBA 0            protective MBR (single 0xEE entry)
    LBA 1            primary GPT header
    LBA 2..33        partition entries (128 x 128 bytes)
    LBA 2048..       partition 1: ESP, FAT32, type GUID
                     C12A7328-F81F-11D2-BA4B-00A0C93EC93B (standard),
                     containing /EFI/BOOT/BOOTX64.EFI, /KERNEL.ELF
                     and any --extra files
    next 1 MiB       partition 2 (optional): raw TushiFS image copied
                     verbatim, custom type GUID
                     54555348-4946-4E58-5401-000000000001
                     ("TUSHFSNX" flavoured, fixed for Tushi OS NEXT;
                     the kernel/installer identifies the partition
                     by this GUID)
    end-33..end-2    backup partition entries
    end-1            backup GPT header

Disk and partition unique GUIDs are derived deterministically
(UUIDv5 over names, sizes and content hashes). The image as a whole
is not byte-reproducible: mtools stamps FAT entries with the current
time and a time-derived volume serial.

The FAT32 filesystem inside the ESP is created with mtools
(mformat/mmd/mcopy), the same dependency as scripts/make-esp.sh.
If mtools is missing the script fails before creating any output:
install it with e.g. `apt install mtools`.

Usage:
    make-gpt.py out.img --esp-size-mib 128 \
        --efi BOOTX64.EFI --kernel kernel.elf \
        [--tushifs disk.img] [--extra UPDATE.TUP=update.tupd ...]

--extra NAME=PATH copies PATH into the ESP at NAME, where NAME is an
8.3 path (directories are created), e.g. --extra EFI/BOOT/STARTUP.NSH=x
or --extra KERNOLD.ELF=kernel-prev.elf. Names are stored uppercase;
components longer than 8.3 are rejected.

The TushiFS partition is sized to the image rounded up to whole MiB;
pass an image whose size is already a whole number of MiB so the
filesystem geometry matches the partition exactly. On any failure
the partial output image is removed.
"""
import argparse
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
import uuid
import zlib

SECTOR = 512
ALIGN_SECTORS = 2048          # 1 MiB
GPT_ENTRIES = 128
GPT_ENTRY_SIZE = 128
GPT_ENTRIES_SECTORS = GPT_ENTRIES * GPT_ENTRY_SIZE // SECTOR  # 32
ESP_TYPE_GUID = uuid.UUID("C12A7328-F81F-11D2-BA4B-00A0C93EC93B")
TUSHIFS_TYPE_GUID = uuid.UUID("54555348-4946-4E58-5401-000000000001")
GUID_NAMESPACE = uuid.UUID("54555348-4F53-4E58-8000-545553484F53")
NAME83_RE = re.compile(r"^[A-Za-z0-9_$\-~]{1,8}(\.[A-Za-z0-9_$\-~]{1,3})?$")


def fail(msg):
    print(f"make-gpt: error: {msg}", file=sys.stderr)
    return 1


def align_up(value, alignment):
    return (value + alignment - 1) // alignment * alignment


def deterministic_guid(kind, size, content_hash):
    return uuid.uuid5(GUID_NAMESPACE, f"tushi-os-next:{kind}:{size}:{content_hash}")


def hash_files(paths):
    h = hashlib.sha256()
    for path in paths:
        with open(path, "rb") as f:
            for chunk in iter(lambda: f.read(1 << 20), b""):
                h.update(chunk)
    return h.hexdigest()


def validate_esp_path(name):
    """Return the normalised (uppercase) ESP path or raise ValueError."""
    parts = name.strip("/").split("/")
    if not parts or any(not NAME83_RE.match(p) for p in parts):
        raise ValueError(
            f"invalid ESP file name {name!r}: components must be 8.3 "
            f"(e.g. KERNEL.ELF, KERNOLD.ELF, EFI/BOOT/BOOTX64.EFI)")
    return "/".join(p.upper() for p in parts)


def gpt_header(my_lba, alternate_lba, first_usable, last_usable,
               disk_guid, entries_lba, entries_crc):
    header = struct.pack(
        "<8sIIIIQQQQ16sQIII",
        b"EFI PART",       # signature
        0x00010000,        # revision 1.0
        92,                # header size
        0,                 # CRC32, filled below
        0,                 # reserved
        my_lba,
        alternate_lba,
        first_usable,
        last_usable,
        disk_guid.bytes_le,
        entries_lba,
        GPT_ENTRIES,
        GPT_ENTRY_SIZE,
        entries_crc,
    )
    crc = zlib.crc32(header) & 0xFFFFFFFF
    header = header[:16] + struct.pack("<I", crc) + header[20:]
    return header + b"\x00" * (SECTOR - len(header))


def gpt_entry(type_guid, unique_guid, first_lba, last_lba, name):
    entry = struct.pack(
        "<16s16sQQQ",
        type_guid.bytes_le,
        unique_guid.bytes_le,
        first_lba,
        last_lba,
        0,  # attributes
    )
    entry += name.encode("utf-16-le")[:72].ljust(72, b"\x00")
    assert len(entry) == GPT_ENTRY_SIZE
    return entry


def protective_mbr(total_sectors):
    mbr = bytearray(SECTOR)
    size = min(total_sectors - 1, 0xFFFFFFFF)
    # status, CHS first (dummy), type 0xEE, CHS last (dummy), LBA, sectors
    mbr[446:462] = struct.pack("<B3sB3sII", 0x00, b"\x00\x02\x00", 0xEE,
                               b"\xfe\xff\xff", 1, size)
    mbr[510:512] = b"\x55\xaa"
    return bytes(mbr)


def run(cmd):
    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode != 0:
        raise RuntimeError(
            f"{' '.join(cmd)} failed: {result.stderr.strip() or result.stdout.strip()}")


def populate_esp(image_path, esp_offset, esp_files):
    """esp_files: list of (esp_path, local_path). Uses mtools."""
    target = f"{image_path}@@{esp_offset}"
    run(["mformat", "-i", target, "-F", "-v", "TUSHI ESP", "::"])
    dirs = set()
    for esp_path, _ in esp_files:
        parts = esp_path.split("/")[:-1]
        for i in range(len(parts)):
            dirs.add("/".join(parts[:i + 1]))
    for d in sorted(dirs, key=lambda p: p.count("/")):
        run(["mmd", "-i", target, f"::/{d}"])
    for esp_path, local_path in esp_files:
        run(["mcopy", "-i", target, local_path, f"::/{esp_path}"])


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Build a GPT image with a FAT32 ESP (mtools required)")
    parser.add_argument("out", help="output disk image")
    parser.add_argument("--esp-size-mib", type=int, default=128,
                        help="ESP size in MiB (default 128, minimum 64)")
    parser.add_argument("--efi", required=True,
                        help="BOOTX64.EFI to install as /EFI/BOOT/BOOTX64.EFI")
    parser.add_argument("--kernel",
                        help="kernel.elf to install as /KERNEL.ELF")
    parser.add_argument("--kernel-sig",
                        help="detached Ed25519 kernel signature "
                             "installed as /KERNEL.SIG (bootloader "
                             "refuses unsigned kernels, M11)")
    parser.add_argument("--tushifs",
                        help="raw TushiFS image for partition 2")
    parser.add_argument("--extra", action="append", default=[],
                        metavar="NAME=PATH",
                        help="extra ESP file, 8.3 name (repeatable)")
    parser.add_argument("--force", action="store_true",
                        help="overwrite the output image if it exists")
    args = parser.parse_args(argv)

    if args.esp_size_mib < 64:
        return fail("--esp-size-mib must be at least 64 for a conformant FAT32 ESP")
    if os.path.exists(args.out) and not args.force:
        return fail(f"{args.out} exists (use --force to overwrite)")

    esp_files = [("EFI/BOOT/BOOTX64.EFI", args.efi)]
    if args.kernel:
        esp_files.append(("KERNEL.ELF", args.kernel))
    if args.kernel_sig:
        esp_files.append(("KERNEL.SIG", args.kernel_sig))
    for extra in args.extra:
        if "=" not in extra:
            return fail(f"--extra expects NAME=PATH, got {extra!r}")
        name, path = extra.split("=", 1)
        try:
            esp_files.append((validate_esp_path(name), path))
        except ValueError as e:
            return fail(str(e))
    seen = set()
    for esp_path, _ in esp_files:
        if esp_path in seen:
            return fail(f"duplicate ESP file {esp_path}")
        seen.add(esp_path)

    inputs = [p for _, p in esp_files]
    if args.tushifs:
        inputs.append(args.tushifs)
    for path in inputs:
        if not os.path.isfile(path):
            return fail(f"input file not found: {path}")
    esp_payload = sum(os.path.getsize(p) for _, p in esp_files)
    if esp_payload > args.esp_size_mib * (1 << 20) - (4 << 20):
        return fail("ESP files do not fit in --esp-size-mib")

    missing = [t for t in ("mformat", "mmd", "mcopy") if not shutil.which(t)]
    if missing:
        return fail(
            f"mtools not found ({', '.join(missing)} missing): install it "
            f"with e.g. `apt install mtools` (same dependency as "
            f"scripts/make-esp.sh)")

    esp_sectors = args.esp_size_mib * ALIGN_SECTORS
    esp_first = ALIGN_SECTORS
    esp_last = esp_first + esp_sectors - 1

    tushifs_first = tushifs_last = None
    tushifs_sectors = 0
    if args.tushifs:
        size = os.path.getsize(args.tushifs)
        if size == 0:
            return fail("--tushifs image is empty")
        if size % (1 << 20) != 0:
            print("make-gpt: warning: TushiFS image size is not a whole "
                  "number of MiB; the partition will be padded and the "
                  "filesystem geometry may not match it", file=sys.stderr)
        tushifs_sectors = align_up(size, 1 << 20) // SECTOR
        tushifs_first = align_up(esp_last + 1, ALIGN_SECTORS)
        tushifs_last = tushifs_first + tushifs_sectors - 1

    content_end = (tushifs_last if tushifs_last is not None else esp_last) + 1
    total_sectors = align_up(content_end + GPT_ENTRIES_SECTORS + 1,
                             ALIGN_SECTORS)
    first_usable = 2 + GPT_ENTRIES_SECTORS
    last_usable = total_sectors - 2 - GPT_ENTRIES_SECTORS

    esp_guid = deterministic_guid(
        "esp", esp_sectors, hash_files([p for _, p in esp_files]))
    partitions = [(ESP_TYPE_GUID, esp_guid, esp_first, esp_last,
                   "EFI System Partition")]
    if args.tushifs:
        tushifs_guid = deterministic_guid(
            "tushifs", tushifs_sectors, hash_files([args.tushifs]))
        partitions.append((TUSHIFS_TYPE_GUID, tushifs_guid,
                           tushifs_first, tushifs_last, "TushiFS"))
    disk_guid = deterministic_guid(
        "disk", total_sectors,
        hashlib.sha256("".join(str(p[1]) for p in partitions)
                       .encode()).hexdigest())

    entries = b"".join(gpt_entry(*p) for p in partitions)
    entries = entries.ljust(GPT_ENTRIES * GPT_ENTRY_SIZE, b"\x00")
    entries_crc = zlib.crc32(entries) & 0xFFFFFFFF
    primary_header = gpt_header(1, total_sectors - 1, first_usable,
                                last_usable, disk_guid, 2, entries_crc)
    backup_entries_lba = total_sectors - 1 - GPT_ENTRIES_SECTORS
    backup_header = gpt_header(total_sectors - 1, 1, first_usable,
                               last_usable, disk_guid, backup_entries_lba,
                               entries_crc)

    tmp_out = args.out + ".tmp"
    try:
        with open(tmp_out, "wb") as f:
            f.truncate(total_sectors * SECTOR)
            if args.tushifs:
                f.seek(tushifs_first * SECTOR)
                with open(args.tushifs, "rb") as src:
                    shutil.copyfileobj(src, f, 1 << 20)
        populate_esp(tmp_out, esp_first * SECTOR, esp_files)
        with open(tmp_out, "r+b") as f:
            f.seek(0)
            f.write(protective_mbr(total_sectors))
            f.seek(SECTOR)
            f.write(primary_header)
            f.seek(2 * SECTOR)
            f.write(entries)
            f.seek(backup_entries_lba * SECTOR)
            f.write(entries)
            f.seek((total_sectors - 1) * SECTOR)
            f.write(backup_header)
        os.replace(tmp_out, args.out)
    except (OSError, RuntimeError) as e:
        try:
            os.unlink(tmp_out)
        except OSError:
            pass
        return fail(str(e))

    print(f"GPT image: {args.out} ({total_sectors * SECTOR // (1 << 20)} MiB)")
    print(f"  ESP     LBA {esp_first}..{esp_last} "
          f"({args.esp_size_mib} MiB FAT32, {len(esp_files)} files)")
    if args.tushifs:
        print(f"  TushiFS LBA {tushifs_first}..{tushifs_last} "
              f"({tushifs_sectors * SECTOR // (1 << 20)} MiB raw)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
