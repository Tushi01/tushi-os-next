#!/usr/bin/env python3
"""Verify the M13 musl build artifacts (review LOW).

Checks, for every binary the disk image ships:
  - ELF64 little-endian x86-64 (class/data/machine);
  - static apps have no PT_INTERP; dynamic apps name exactly
    the expected interpreter; badinterp fixtures name theirs;
  - ld-musl/libc.so copies are byte-identical to the toolchain
    libc (a stale copy after a musl-tools upgrade fails here);
  - the interp-loadmin fixture really has load_min != 0.

Exits non-zero with one line per failure. No silent skips: a
missing file is a failure.
"""
import argparse
import hashlib
import struct
import sys
from pathlib import Path

STATIC = ["musl-hello", "musl-fileio", "musl-stress",
          "musl-time-signal", "musl-proc", "musl-pthread",
          "musl-syscall", "musl-review",
          "musl-epoll", "musl-unix", "musl-inet",
          "musl-wayland", "musl-wayland-real"]
DYN_LD_MUSL = ["musl-dyn-hello", "musl-dyn-lib", "musl-dlopen",
               "musl-dyn-tls"]
BADINTERP = {
    "musl-badinterp-foreign": "/lib/ld-linux-x86-64.so.2",
    "musl-badinterp-malformed": "/bin/bad-elf",
    "musl-badinterp-nonexec": "/etc/motd",
    "musl-badinterp-relative": "lib/ld.so",
    "musl-badinterp-etexec": "/bin/musl-hello",
    "musl-badinterp-selfinterp": "/bin/musl-dyn-hello",
}

failures = []


def check(cond, msg):
    if not cond:
        failures.append(msg)


def parse_elf(path):
    data = path.read_bytes()
    if len(data) < 64 or data[:4] != b"\x7fELF":
        return None, data
    check(data[4] == 2, f"{path.name}: not ELFCLASS64")
    check(data[5] == 1, f"{path.name}: not little-endian")
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    check(e_machine == 62, f"{path.name}: e_machine={e_machine}, want 62")
    e_phoff = struct.unpack_from("<Q", data, 32)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 54)
    interp = None
    load_min = None
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type = struct.unpack_from("<I", data, off)[0]
        p_offset, p_vaddr, _p_paddr, p_filesz, p_memsz = \
            struct.unpack_from("<QQQQQ", data, off + 8)
        if p_type == 3:  # PT_INTERP
            raw = data[p_offset:p_offset + p_filesz]
            interp = raw.split(b"\0")[0].decode()
        elif p_type == 1 and p_memsz > 0:  # PT_LOAD
            load_min = p_vaddr if load_min is None \
                else min(load_min, p_vaddr)
    return {"type": e_type, "interp": interp,
            "load_min": load_min}, data


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build-dir", required=True)
    ap.add_argument("--musl-libc", required=True)
    args = ap.parse_args()
    build = Path(args.build_dir)

    def load(name):
        path = build / name
        if not path.is_file():
            failures.append(f"{name}: missing")
            return None, b""
        return parse_elf(path)

    for name in STATIC:
        info, _ = load(name)
        if info:
            check(info["interp"] is None,
                  f"{name}: static app has PT_INTERP {info['interp']}")
    info, _ = load("musl-static-pie")
    if info:
        check(info["type"] == 3 and info["interp"] is None,
              "musl-static-pie: want ET_DYN without PT_INTERP")
    for name in DYN_LD_MUSL:
        info, _ = load(name)
        if info:
            check(info["interp"] == "/lib/ld-musl-x86_64.so.1",
                  f"{name}: PT_INTERP={info['interp']}")
    info, _ = load("musl-dyn-loadmin")
    if info:
        check(info["interp"] == "/lib/interp-loadmin.so.1",
              f"musl-dyn-loadmin: PT_INTERP={info['interp']}")
    for name, want in BADINTERP.items():
        info, _ = load(name)
        if info:
            check(info["interp"] == want,
                  f"{name}: PT_INTERP={info['interp']}, want {want}")
    for name in ["libmusltest.so", "ld-musl-x86_64.so.1", "libc.so"]:
        info, _ = load(name)
        if info:
            check(info["type"] == 3, f"{name}: want ET_DYN")
            check(info["interp"] is None,
                  f"{name}: unexpected PT_INTERP {info['interp']}")
    info, _ = load("interp-loadmin.so.1")
    if info:
        check(info["type"] == 3 and info["interp"] is None,
              "interp-loadmin.so.1: want ET_DYN, no PT_INTERP")
        check(info["load_min"] not in (None, 0),
              f"interp-loadmin.so.1: load_min={info['load_min']}, "
              "want != 0")

    toolchain = Path(args.musl_libc)
    if not toolchain.is_file():
        failures.append(f"musl libc missing at {toolchain}")
    else:
        want = hashlib.sha256(toolchain.read_bytes()).hexdigest()
        for name in ["ld-musl-x86_64.so.1", "libc.so"]:
            path = build / name
            if path.is_file():
                got = hashlib.sha256(path.read_bytes()).hexdigest()
                check(got == want,
                      f"{name}: stale copy (sha256 != toolchain)")

    if failures:
        for f in failures:
            print(f"MUSL-VERIFY-FAIL {f}")
        return 1
    print("MUSL-VERIFY-OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
