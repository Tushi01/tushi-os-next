#!/usr/bin/env python3
"""Create and verify Tushi OS NEXT update packages (format v1).

Format (shared contract: kernel/update_pkg.h — keep the two in sync).
A package is a fixed 128-byte header followed by the opaque payload
(today: the raw bytes of the file to install, e.g. kernel.elf).
All integers are little-endian.

    offset size field
         0    4 magic           "TUPD"
         4    4 header_len      128
         8    4 format_version  1
        12    4 package_version monotonic release number; the updater
                                 must refuse <= installed unless forced
        16    8 payload_len     payload size in bytes (> 0)
        24   32 payload_sha256  SHA-256 of the payload alone
        56   32 hmac_sha256     HMAC-SHA256(key, header with this field
                                 zeroed || payload)
        88   32 target          NUL-padded ASCII ESP path, e.g.
                                 "/KERNEL.ELF" (advisory: the updater
                                 checks it against its own allowlist)
       120    4 flags           0 in v1
       124    4 reserved        0

Total file size is exactly header_len + payload_len.

The HMAC key is a shared secret read from a hex file (--key-file,
16-64 bytes after hex decoding; 32 bytes recommended). It is never
printed. Symmetric authentication only: anyone holding the key can
forge packages. This detects corruption/casual tampering; it is not
a substitute for Secure Boot signing.

Usage:
    update_pkg.py create --payload kernel.elf --out update.tupd \
        --version 7 --target /KERNEL.ELF --key-file update.key
    update_pkg.py verify --pkg update.tupd --key-file update.key
    update_pkg.py verify --pkg update.tupd --key-file update.key \
        --extract kernel.elf.out
"""
import argparse
import hashlib
import hmac
import os
import struct
import sys

MAGIC = b"TUPD"
HEADER_LEN = 128
FORMAT_VERSION = 1
TARGET_MAX = 32
OFF_HMAC = 56
HEADER_STRUCT = struct.Struct("<4sIIIQ32s32s32sII")
assert HEADER_STRUCT.size == HEADER_LEN


def fail(msg):
    print(f"update_pkg: error: {msg}", file=sys.stderr)
    return 1


def read_key(path):
    with open(path, "r", encoding="ascii") as f:
        text = "".join(f.read().split())
    try:
        key = bytes.fromhex(text)
    except ValueError:
        raise ValueError(f"{path}: not valid hex")
    if not 16 <= len(key) <= 64:
        raise ValueError(
            f"{path}: key must be 16-64 bytes after hex decoding "
            f"(got {len(key)}); 32 bytes recommended")
    return key


def validate_target(target):
    if not target.startswith("/") or len(target) < 2:
        raise ValueError("target must be an absolute ESP path like /KERNEL.ELF")
    if len(target.encode("ascii", "strict")) >= TARGET_MAX:
        raise ValueError(f"target must fit {TARGET_MAX - 1} ASCII chars")
    if any(c <= " " or c > "~" for c in target):
        raise ValueError("target must be printable ASCII without spaces")
    if ".." in target.split("/"):
        raise ValueError("target must not contain '..' components")


def build_package(payload, version, target, key):
    validate_target(target)
    if not payload:
        raise ValueError("payload is empty")
    if not 0 <= version <= 0xFFFFFFFF:
        raise ValueError("version must fit in 32 bits")
    header = HEADER_STRUCT.pack(
        MAGIC, HEADER_LEN, FORMAT_VERSION, version, len(payload),
        hashlib.sha256(payload).digest(), b"\x00" * 32,
        target.encode("ascii"), 0, 0)
    mac = hmac.new(key, header + payload, hashlib.sha256).digest()
    header = header[:OFF_HMAC] + mac + header[OFF_HMAC + 32:]
    return header + payload


def parse_and_verify(pkg, key):
    """Return (meta dict, payload) or raise ValueError."""
    if len(pkg) < HEADER_LEN:
        raise ValueError("file shorter than the 128-byte header")
    (magic, header_len, fmt_version, version, payload_len,
     payload_sha, mac, target_raw, flags, reserved) = \
        HEADER_STRUCT.unpack(pkg[:HEADER_LEN])
    if magic != MAGIC:
        raise ValueError("bad magic (not a TUPD package)")
    if header_len != HEADER_LEN or fmt_version != FORMAT_VERSION:
        raise ValueError(
            f"unsupported format: header_len={header_len} "
            f"format_version={fmt_version}")
    if flags != 0 or reserved != 0:
        raise ValueError("nonzero flags/reserved in v1 package")
    if payload_len == 0:
        raise ValueError("payload_len is zero")
    if len(pkg) != HEADER_LEN + payload_len:
        raise ValueError(
            f"size mismatch: file is {len(pkg)} bytes, header says "
            f"{HEADER_LEN} + {payload_len}")
    nul = target_raw.find(b"\x00")
    if nul < 0 or any(target_raw[nul:]):
        raise ValueError("target field is not NUL-padded")
    try:
        target = target_raw[:nul].decode("ascii")
    except UnicodeDecodeError:
        raise ValueError("target is not ASCII")
    validate_target(target)
    payload = pkg[HEADER_LEN:]
    if not hmac.compare_digest(hashlib.sha256(payload).digest(),
                               payload_sha):
        raise ValueError("payload SHA-256 mismatch (corrupt payload)")
    zeroed = pkg[:OFF_HMAC] + b"\x00" * 32 + pkg[OFF_HMAC + 32:HEADER_LEN]
    expected = hmac.new(key, zeroed + payload, hashlib.sha256).digest()
    if not hmac.compare_digest(expected, mac):
        raise ValueError("HMAC mismatch (wrong key or tampered package)")
    meta = {
        "format_version": fmt_version,
        "package_version": version,
        "payload_len": payload_len,
        "payload_sha256": payload_sha.hex(),
        "target": target,
    }
    return meta, payload


def cmd_create(args):
    try:
        key = read_key(args.key_file)
        with open(args.payload, "rb") as f:
            payload = f.read()
        pkg = build_package(payload, args.version, args.target, key)
    except (OSError, ValueError) as e:
        return fail(str(e))
    if os.path.exists(args.out) and not args.force:
        return fail(f"{args.out} exists (use --force to overwrite)")
    try:
        with open(args.out, "wb") as f:
            f.write(pkg)
    except OSError as e:
        return fail(str(e))
    print(f"created {args.out}: version={args.version} "
          f"target={args.target} payload={len(payload)} bytes "
          f"sha256={hashlib.sha256(payload).hexdigest()}")
    return 0


def cmd_verify(args):
    try:
        key = read_key(args.key_file)
        with open(args.pkg, "rb") as f:
            pkg = f.read()
        meta, payload = parse_and_verify(pkg, key)
    except (OSError, ValueError) as e:
        return fail(str(e))
    print(f"OK {args.pkg}: format_version={meta['format_version']} "
          f"package_version={meta['package_version']} "
          f"target={meta['target']} payload={meta['payload_len']} bytes "
          f"sha256={meta['payload_sha256']}")
    if args.extract:
        if os.path.exists(args.extract) and not args.force:
            return fail(f"{args.extract} exists (use --force to overwrite)")
        try:
            with open(args.extract, "wb") as f:
                f.write(payload)
        except OSError as e:
            return fail(str(e))
        print(f"extracted payload to {args.extract}")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Create/verify Tushi OS NEXT update packages (TUPD v1)")
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("create", help="build a package from a payload file")
    p.add_argument("--payload", required=True, help="payload file (e.g. kernel.elf)")
    p.add_argument("--out", required=True, help="package file to write")
    p.add_argument("--version", required=True, type=int,
                   help="monotonic package version")
    p.add_argument("--target", default="/KERNEL.ELF",
                   help="ESP path the payload installs to (default /KERNEL.ELF)")
    p.add_argument("--key-file", required=True, help="hex HMAC key file")
    p.add_argument("--force", action="store_true", help="overwrite --out")
    p.set_defaults(func=cmd_create)

    p = sub.add_parser("verify", help="verify digest + HMAC of a package")
    p.add_argument("--pkg", required=True, help="package file")
    p.add_argument("--key-file", required=True, help="hex HMAC key file")
    p.add_argument("--extract", help="also write the payload to this file")
    p.add_argument("--force", action="store_true", help="overwrite --extract")
    p.set_defaults(func=cmd_verify)

    args = parser.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
