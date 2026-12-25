#!/usr/bin/env python3
"""Create/verify Tushi OS NEXT update packages (format v2, M11).

Packages are signed with Ed25519 (RFC 8032, implemented here in
pure Python for the host tool; the OS/bootloader verify with
crypto/ed25519.c). The private seed is read from a hex file and
never printed. For production it must live OFFLINE/off-device;
the Makefile fixture uses a published TEST seed (00..1f) whose
public key is embedded in crypto/update_key.h.

    update_pkg.py create --payload kernel.elf --out update.tupd \
        --version 7 --target /KERNEL.ELF \
        --signing-key-file seed.hex --key-id tushi-test-key-1
    update_pkg.py verify --pkg update.tupd \
        --public-key-file pubkey.hex --key-id tushi-test-key-1
    update_pkg.py pubkey --signing-key-file seed.hex
    update_pkg.py sign-file --signing-key-file seed.hex \
        --in kernel.elf --out kernel.sig
    update_pkg.py verify-file --public-key-file pubkey.hex \
        --in kernel.elf --sig kernel.sig

Legacy v1 HMAC packages can still be created with
`create-legacy-hmac` ONLY as a regression fixture: the updater
rejects them (UPDATE-REJECTED legacy-hmac).
"""
import argparse
import hashlib
import hmac
import os
import struct
import sys

MAGIC = b"TUPD"
HEADER_LEN = 256
FORMAT_VERSION = 2
DOMAIN = b"TUSHI-UPDATE-V2\x00"
KERNEL_DOMAIN = b"TUSHI-KERNEL-V1\x00"
HEADER_STRUCT = struct.Struct("<4sIIIQ32s64s32s32sII64s")
assert HEADER_STRUCT.size == HEADER_LEN, HEADER_STRUCT.size

# ---- Ed25519 (RFC 8032) pure Python, signing + verification ----
_P = 2**255 - 19
_L = 2**252 + 27742317777372353535851937790883648493
_D = (-121665 * pow(121666, _P - 2, _P)) % _P
_B = (15112221349535400772501151409588531511454012693041857206046113283949847762202,
      4 * pow(5, _P - 2, _P) % _P)


def _add(P, Q):
    x1, y1 = P
    x2, y2 = Q
    t = _D * x1 * x2 * y1 * y2 % _P
    return ((x1 * y2 + x2 * y1) * pow(1 + t, _P - 2, _P) % _P,
            (y1 * y2 + x1 * x2) * pow(1 - t, _P - 2, _P) % _P)


def _mul(P, e):
    R = (0, 1)
    while e:
        if e & 1:
            R = _add(R, P)
        P = _add(P, P)
        e >>= 1
    return R


def _enc(P):
    x, y = P
    b = bytearray(y.to_bytes(32, "little"))
    b[31] |= (x & 1) << 7
    return bytes(b)


def _decode(data):
    if len(data) != 32:
        raise ValueError("bad point length")
    sign = data[31] >> 7
    y = int.from_bytes(data, "little") & ((1 << 255) - 1)
    if y >= _P:
        raise ValueError("non-canonical y")
    u = (y * y - 1) % _P
    v = (_D * y * y + 1) % _P
    x = u * pow(v, 3, _P) * pow(u * pow(v, 7, _P), (_P - 5) // 8, _P) % _P
    if v * x * x % _P == (-u) % _P:
        x = x * pow(2, (_P - 1) // 4, _P) % _P
    if v * x * x % _P != u:
        raise ValueError("point not on curve")
    if x == 0 and sign:
        raise ValueError("x=0 with sign bit")
    if (x & 1) != sign:
        x = (-x) % _P
    return (x, y)


def ed25519_publickey(seed):
    h = hashlib.sha512(seed).digest()
    a = int.from_bytes(h[:32], "little") & ((1 << 254) - 8) | (1 << 254)
    return _enc(_mul(_B, a))


def ed25519_sign(seed, msg):
    h = hashlib.sha512(seed).digest()
    a = int.from_bytes(h[:32], "little") & ((1 << 254) - 8) | (1 << 254)
    pub = _enc(_mul(_B, a))
    r = int.from_bytes(hashlib.sha512(h[32:] + msg).digest(),
                       "little") % _L
    R = _enc(_mul(_B, r))
    k = int.from_bytes(hashlib.sha512(R + pub + msg).digest(),
                       "little") % _L
    S = (r + k * a) % _L
    return R + S.to_bytes(32, "little")


def ed25519_verify(pub, sig, msg):
    if len(pub) != 32 or len(sig) != 64:
        return False
    R_bytes, S = sig[:32], int.from_bytes(sig[32:], "little")
    if S >= _L:
        return False
    try:
        A = _decode(pub)
        R = _decode(R_bytes)
    except ValueError:
        return False
    k = int.from_bytes(hashlib.sha512(R_bytes + pub + msg).digest(),
                       "little") % _L
    return _enc(_mul(_B, S)) == _enc(_add(R, _mul(A, k)))


# ---- package format ----
def fail(msg):
    print(f"update_pkg: error: {msg}", file=sys.stderr)
    return 1


def read_hex(path, want_len, what):
    with open(path, "r", encoding="ascii") as f:
        text = "".join(f.read().split())
    try:
        data = bytes.fromhex(text)
    except ValueError:
        raise ValueError(f"{path}: not valid hex")
    if len(data) != want_len:
        raise ValueError(f"{path}: {what} must be {want_len} bytes "
                         f"(got {len(data)})")
    return data


def validate_target(target):
    if not target.startswith("/") or len(target) < 2:
        raise ValueError("target must be an absolute ESP path")
    if len(target.encode("ascii", "strict")) >= 32:
        raise ValueError("target must fit 31 ASCII chars")
    if any(c <= " " or c > "~" for c in target):
        raise ValueError("target must be printable ASCII, no spaces")
    if ".." in target.split("/"):
        raise ValueError("target must not contain '..'")


def build_package(payload, version, target, seed, key_id):
    validate_target(target)
    if not payload:
        raise ValueError("payload is empty")
    if not 0 <= version <= 0xFFFFFFFF:
        raise ValueError("version must fit in 32 bits")
    if not key_id or len(key_id.encode("ascii")) >= 32:
        raise ValueError("key-id must fit 31 ASCII chars")
    kernel_sig = ed25519_sign(seed, KERNEL_DOMAIN + payload)
    header = HEADER_STRUCT.pack(
        MAGIC, HEADER_LEN, FORMAT_VERSION, version, len(payload),
        hashlib.sha256(payload).digest(), b"\x00" * 64,
        target.encode("ascii"), key_id.encode("ascii"), 0, 0,
        kernel_sig)
    sig = ed25519_sign(seed, DOMAIN + header + payload)
    header = header[:56] + sig + header[120:]
    return header + payload


def parse_and_verify(pkg, pubkey, expected_key_id):
    if len(pkg) < HEADER_LEN:
        raise ValueError("file shorter than the 256-byte header")
    (magic, header_len, fmt, version, payload_len, payload_sha, sig,
     target_raw, key_id_raw, flags, reserved,
     kernel_sig) = HEADER_STRUCT.unpack(pkg[:HEADER_LEN])
    if magic != MAGIC:
        raise ValueError("bad magic (not a TUPD package)")
    if fmt == 1:
        raise ValueError("legacy v1 HMAC package: refused")
    if header_len != HEADER_LEN or fmt != FORMAT_VERSION:
        raise ValueError(f"unsupported format header_len={header_len} "
                         f"format_version={fmt}")
    if flags or reserved:
        raise ValueError("nonzero flags/reserved")
    if payload_len == 0 or len(pkg) != HEADER_LEN + payload_len:
        raise ValueError("size mismatch")
    def field(raw, what):
        nul = raw.find(b"\x00")
        if nul < 0 or any(raw[nul:]):
            raise ValueError(f"{what} not NUL-padded")
        return raw[:nul].decode("ascii")
    target = field(target_raw, "target")
    key_id = field(key_id_raw, "key_id")
    validate_target(target)
    if expected_key_id is not None and key_id != expected_key_id:
        raise ValueError(f"key_id {key_id!r} != expected "
                         f"{expected_key_id!r}")
    payload = pkg[HEADER_LEN:]
    if not hmac.compare_digest(hashlib.sha256(payload).digest(),
                               payload_sha):
        raise ValueError("payload SHA-256 mismatch")
    zeroed = pkg[:56] + b"\x00" * 64 + pkg[120:HEADER_LEN]
    if not ed25519_verify(pubkey, sig, DOMAIN + zeroed + payload):
        raise ValueError("Ed25519 package signature invalid")
    if not ed25519_verify(pubkey, kernel_sig, KERNEL_DOMAIN + payload):
        raise ValueError("Ed25519 kernel signature invalid")
    return {"package_version": version, "target": target,
            "key_id": key_id, "payload_len": payload_len,
            "payload_sha256": payload_sha.hex()}, payload


def cmd_create(args):
    try:
        seed = read_hex(args.signing_key_file, 32, "signing seed")
        with open(args.payload, "rb") as f:
            payload = f.read()
        pkg = build_package(payload, args.version, args.target, seed,
                            args.key_id)
    except (OSError, ValueError) as e:
        return fail(str(e))
    if os.path.exists(args.out) and not args.force:
        return fail(f"{args.out} exists (use --force)")
    with open(args.out, "wb") as f:
        f.write(pkg)
    print(f"created {args.out}: version={args.version} "
          f"target={args.target} key_id={args.key_id} "
          f"payload={len(payload)} bytes")
    return 0


def cmd_verify(args):
    try:
        pub = read_hex(args.public_key_file, 32, "public key")
        with open(args.pkg, "rb") as f:
            pkg = f.read()
        meta, payload = parse_and_verify(pkg, pub, args.key_id)
    except (OSError, ValueError) as e:
        return fail(str(e))
    print(f"OK {args.pkg}: version={meta['package_version']} "
          f"target={meta['target']} key_id={meta['key_id']} "
          f"payload={meta['payload_len']} bytes")
    if args.extract:
        if os.path.exists(args.extract) and not args.force:
            return fail(f"{args.extract} exists (use --force)")
        with open(args.extract, "wb") as f:
            f.write(payload)
    return 0


def cmd_pubkey(args):
    try:
        seed = read_hex(args.signing_key_file, 32, "signing seed")
    except (OSError, ValueError) as e:
        return fail(str(e))
    print(ed25519_publickey(seed).hex())
    return 0


def cmd_sign_file(args):
    try:
        seed = read_hex(args.signing_key_file, 32, "signing seed")
        with open(args.infile, "rb") as f:
            data = f.read()
    except (OSError, ValueError) as e:
        return fail(str(e))
    sig = ed25519_sign(seed, KERNEL_DOMAIN + data)
    if os.path.exists(args.out) and not args.force:
        return fail(f"{args.out} exists (use --force)")
    with open(args.out, "wb") as f:
        f.write(sig)
    print(f"signed {args.infile} -> {args.out} ({len(data)} bytes)")
    return 0


def cmd_verify_file(args):
    try:
        pub = read_hex(args.public_key_file, 32, "public key")
        with open(args.infile, "rb") as f:
            data = f.read()
        with open(args.sig, "rb") as f:
            sig = f.read()
    except (OSError, ValueError) as e:
        return fail(str(e))
    if not ed25519_verify(pub, sig, KERNEL_DOMAIN + data):
        return fail("kernel signature invalid")
    print(f"OK {args.infile}: kernel signature valid")
    return 0


def cmd_create_legacy(args):
    """Regression fixture only: v1 HMAC package the updater rejects."""
    try:
        with open(args.key_file, "r", encoding="ascii") as f:
            key = bytes.fromhex("".join(f.read().split()))
        with open(args.payload, "rb") as f:
            payload = f.read()
        validate_target(args.target)
    except (OSError, ValueError) as e:
        return fail(str(e))
    legacy = struct.Struct("<4sIIIQ32s32s32sII")
    header = legacy.pack(MAGIC, 128, 1, args.version, len(payload),
                         hashlib.sha256(payload).digest(), b"\x00" * 32,
                         args.target.encode("ascii"), 0, 0)
    mac = hmac.new(key, header + payload, hashlib.sha256).digest()
    header = header[:56] + mac + header[88:]
    if os.path.exists(args.out) and not args.force:
        return fail(f"{args.out} exists (use --force)")
    with open(args.out, "wb") as f:
        f.write(header + payload)
    print(f"created LEGACY HMAC fixture {args.out} "
          f"(updater must reject it)")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Tushi OS NEXT update packages (TUPD v2 Ed25519)")
    sub = parser.add_subparsers(dest="command", required=True)

    p = sub.add_parser("create")
    p.add_argument("--payload", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--version", required=True, type=int)
    p.add_argument("--target", default="/KERNEL.ELF")
    p.add_argument("--signing-key-file", required=True,
                   help="hex Ed25519 seed (32 bytes), offline/private")
    p.add_argument("--key-id", required=True)
    p.add_argument("--force", action="store_true")
    p.set_defaults(func=cmd_create)

    p = sub.add_parser("verify")
    p.add_argument("--pkg", required=True)
    p.add_argument("--public-key-file", required=True)
    p.add_argument("--key-id")
    p.add_argument("--extract")
    p.add_argument("--force", action="store_true")
    p.set_defaults(func=cmd_verify)

    p = sub.add_parser("pubkey")
    p.add_argument("--signing-key-file", required=True)
    p.set_defaults(func=cmd_pubkey)

    p = sub.add_parser("sign-file")
    p.add_argument("--signing-key-file", required=True)
    p.add_argument("--in", dest="infile", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--force", action="store_true")
    p.set_defaults(func=cmd_sign_file)

    p = sub.add_parser("verify-file")
    p.add_argument("--public-key-file", required=True)
    p.add_argument("--in", dest="infile", required=True)
    p.add_argument("--sig", required=True)
    p.set_defaults(func=cmd_verify_file)

    p = sub.add_parser("create-legacy-hmac")
    p.add_argument("--payload", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--version", required=True, type=int)
    p.add_argument("--target", default="/KERNEL.ELF")
    p.add_argument("--key-file", required=True)
    p.add_argument("--force", action="store_true")
    p.set_defaults(func=cmd_create_legacy)

    args = parser.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
