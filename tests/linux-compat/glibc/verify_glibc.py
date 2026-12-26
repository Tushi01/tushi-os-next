#!/usr/bin/env python3
"""Build-time verification for the glibc apps (track C +
SWARM2 track E glibc2), mirroring tools/verify_musl.py:
every app is ELF64/x86-64 with PT_INTERP exactly
/lib64/ld-linux-x86-64.so.2 and DT_NEEDED libc.so.6 (system
binaries additionally their real NEEDED set), and every
host copy in build/ (ld-linux, libc, libraries, unmodified
system binaries) is byte-identical to the host system file
(never stale, never committed). Fails loudly, never skips."""
import argparse
import hashlib
import os
import struct
import sys

INTERP = b"/lib64/ld-linux-x86-64.so.2"


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def elf_info(path):
    """Return (interp, [needed...]) for an ELF64 LE file."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        sys.exit(f"verify_glibc: {path}: not ELF64 LE")
    (machine,) = struct.unpack_from("<H", data, 18)
    if machine != 62:
        sys.exit(f"verify_glibc: {path}: machine {machine} != x86-64")
    (phoff,) = struct.unpack_from("<Q", data, 32)
    (phentsize, phnum) = struct.unpack_from("<HH", data, 54)
    interp = None
    dyn = None
    loads = []
    for i in range(phnum):
        off = phoff + i * phentsize
        p_type, _flags = struct.unpack_from("<II", data, off)
        p_offset, p_vaddr, _paddr, p_filesz = struct.unpack_from(
            "<QQQQ", data, off + 8)
        if p_type == 1:  # PT_LOAD
            loads.append((p_vaddr, p_offset, p_filesz))
        elif p_type == 3:  # PT_INTERP
            interp = data[p_offset:p_offset + p_filesz].rstrip(b"\0")
        elif p_type == 2:  # PT_DYNAMIC
            dyn = (p_offset, p_filesz)
    needed = []
    if dyn:
        strtab = None
        needed_offs = []
        for j in range(dyn[1] // 16):
            tag, val = struct.unpack_from("<qQ", data, dyn[0] + j * 16)
            if tag == 0:
                break
            if tag == 5:  # DT_STRTAB (vaddr)
                strtab = val
            elif tag == 1:  # DT_NEEDED
                needed_offs.append(val)
        if strtab is not None and needed_offs:
            base = None
            for vaddr, offset, filesz in loads:
                if vaddr <= strtab < vaddr + filesz:
                    base = offset + (strtab - vaddr)
                    break
            if base is None:
                sys.exit(f"verify_glibc: {path}: DT_STRTAB unmapped")
            for noff in needed_offs:
                end = data.index(b"\0", base + noff)
                needed.append(data[base + noff:end].decode())
    return interp, needed


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build-dir", required=True)
    ap.add_argument("--glibc-ld", required=True)
    ap.add_argument("--glibc-libc", required=True)
    ap.add_argument("--sys-sed", required=True)
    ap.add_argument("--sys-grep", required=True)
    ap.add_argument("--sys-pcre2", required=True)
    ap.add_argument("--sys-acl", required=True)
    ap.add_argument("--sys-selinux", required=True)
    ap.add_argument("--sys-ls", required=True)
    ap.add_argument("--sys-cat", required=True)
    ap.add_argument("--sys-cp", required=True)
    ap.add_argument("--sys-mkdir", required=True)
    ap.add_argument("--sys-rm", required=True)
    ap.add_argument("--sys-head", required=True)
    ap.add_argument("--sys-wc", required=True)
    ap.add_argument("--sys-mawk", required=True)
    ap.add_argument("--sys-attr", required=True)
    ap.add_argument("--sys-libm", required=True)
    ap.add_argument("--sys-nss-files", required=True)
    ap.add_argument("--sys-locale-dir", required=True)
    ap.add_argument("--sys-libgcc-s", required=True)
    args = ap.parse_args()
    b = args.build_dir

    apps = {
        "glibc-hello": ["libc.so.6"],
        "glibc-fileio": ["libc.so.6"],
        "glibc-pthread": ["libc.so.6"],
        "glibc-dlopen": ["libc.so.6"],
        "glibc-syscall": ["libc.so.6"],
        "glibc-pthread2": ["libc.so.6"],
        "sed-sys": ["libacl.so.1", "libselinux.so.1", "libc.so.6"],
        "grep-sys": ["libpcre2-8.so.0", "libc.so.6"],
        "ls-sys": ["libselinux.so.1", "libc.so.6"],
        "cat-sys": ["libc.so.6"],
        "cp-sys": ["libselinux.so.1", "libacl.so.1",
                   "libattr.so.1", "libc.so.6"],
        "mkdir-sys": ["libselinux.so.1", "libc.so.6"],
        "rm-sys": ["libc.so.6"],
        "head-sys": ["libc.so.6"],
        "wc-sys": ["libc.so.6"],
        "mawk-sys": ["libm.so.6", "libc.so.6"],
    }
    for name, want_needed in apps.items():
        path = os.path.join(b, name)
        interp, needed = elf_info(path)
        if interp != INTERP:
            sys.exit(f"verify_glibc: {name}: PT_INTERP {interp!r} "
                     f"!= {INTERP!r}")
        if sorted(needed) != sorted(want_needed):
            sys.exit(f"verify_glibc: {name}: DT_NEEDED {needed} "
                     f"!= {want_needed}")

    copies = [
        ("glibc/ld-linux-x86-64.so.2", args.glibc_ld),
        ("glibc/libc.so.6", args.glibc_libc),
        ("glibc/libpcre2-8.so.0", args.sys_pcre2),
        ("glibc/libacl.so.1", args.sys_acl),
        ("glibc/libselinux.so.1", args.sys_selinux),
        ("sed-sys", args.sys_sed),
        ("grep-sys", args.sys_grep),
        ("ls-sys", args.sys_ls),
        ("cat-sys", args.sys_cat),
        ("cp-sys", args.sys_cp),
        ("mkdir-sys", args.sys_mkdir),
        ("rm-sys", args.sys_rm),
        ("head-sys", args.sys_head),
        ("wc-sys", args.sys_wc),
        ("mawk-sys", args.sys_mawk),
        ("glibc/libattr.so.1", args.sys_attr),
        ("glibc/libm.so.6", args.sys_libm),
        ("glibc/libnss_files.so.2", args.sys_nss_files),
        ("glibc/libgcc_s.so.1", args.sys_libgcc_s),
    ]
    # Real Ubuntu C.UTF-8 locale category files.
    for name in ("LC_ADDRESS", "LC_COLLATE", "LC_CTYPE",
                 "LC_IDENTIFICATION", "LC_MEASUREMENT",
                 "LC_MONETARY", "LC_NAME", "LC_NUMERIC",
                 "LC_PAPER", "LC_TELEPHONE", "LC_TIME",
                 "LC_MESSAGES/SYS_LC_MESSAGES"):
        copies.append((f"glibc/locale/C.utf8/{name}",
                       os.path.join(args.sys_locale_dir, name)))
    for rel, host in copies:
        built = os.path.join(b, rel)
        if sha256(built) != sha256(os.path.realpath(host)):
            sys.exit(f"verify_glibc: {rel} is not byte-identical "
                     f"to host {host} (stale copy?)")
        if "/locale/" in rel:
            continue
        interp, _ = elf_info(built)
        # libc.so.6 itself carries PT_INTERP (it is runnable);
        # the loader and the other libraries must not.
        if rel.startswith("glibc/") \
                and rel not in ("glibc/libc.so.6",
                                "glibc/libm.so.6") \
                and interp is not None:
            sys.exit(f"verify_glibc: {rel} unexpectedly has "
                     f"PT_INTERP {interp!r}")
    print("verify_glibc: OK (interp, NEEDED, byte-identical copies)")


if __name__ == "__main__":
    main()
