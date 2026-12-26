#!/usr/bin/env python3
"""Build-time verification for the CPython musl static build
(SWARM2 track C): interpreter is a static x86-64 ELF (no
PT_INTERP, no PT_DYNAMIC -- nothing to dlopen), both the
binary fits both the TushiFS max file size
((12+1024)*4096 = 4,243,456 B) and the kernel
EXEC_IMAGE_MAX (4 MiB, kernel/process.c), the stdlib zip
fits the TushiFS limit, and the zip contains
exactly the committed stdlib file list, stored entries."""
import struct
import sys
import zipfile

MAX_FILE = (12 + 1024) * 4096
EXEC_IMAGE_MAX = 4 * 1024 * 1024


def fail(msg):
    sys.exit(f"python-verify: FAIL {msg}")


def check_elf(path):
    data = open(path, "rb").read()
    if len(data) > EXEC_IMAGE_MAX:
        fail(f"{path} {len(data)} B > kernel EXEC_IMAGE_MAX "
             f"{EXEC_IMAGE_MAX} B (TushiFS max {MAX_FILE} B)")
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        fail(f"{path} not ELF64 little-endian")
    e_machine = struct.unpack_from("<H", data, 18)[0]
    if e_machine != 62:
        fail(f"{path} e_machine {e_machine} != x86-64 (62)")
    e_phoff = struct.unpack_from("<Q", data, 32)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 54)
    types = [struct.unpack_from("<I", data, e_phoff + i * e_phentsize)[0]
             for i in range(e_phnum)]
    if 3 in types:  # PT_INTERP
        fail(f"{path} has PT_INTERP (not static)")
    if 2 in types:  # PT_DYNAMIC
        fail(f"{path} has PT_DYNAMIC (not fully static)")
    print(f"python-verify: {path} static x86-64 ELF, "
          f"{len(data)} B (limit {EXEC_IMAGE_MAX})")


def check_zip(path, listfile):
    import os
    size = os.path.getsize(path)
    if size > MAX_FILE:
        fail(f"{path} {size} B > TushiFS max {MAX_FILE} B")
    want = [l.strip()[:-3] + ".pyc" for l in open(listfile)
            if l.strip() and not l.startswith("#")]
    with zipfile.ZipFile(path) as z:
        infos = z.infolist()
        got = [i.filename for i in infos]
        if got != want:
            fail(f"zip entries differ from {listfile}: "
                 f"extra={sorted(set(got) - set(want))} "
                 f"missing={sorted(set(want) - set(got))}")
        bad = [i.filename for i in infos
               if i.compress_type != zipfile.ZIP_STORED]
        if bad:
            fail(f"zip entries not stored (no zlib): {bad}")
    print(f"python-verify: {path} {len(want)} stdlib files "
          f"stored, {size} B (limit {MAX_FILE})")


if __name__ == "__main__":
    check_elf(sys.argv[1])
    check_zip(sys.argv[2], sys.argv[3])
    print("python-verify: OK")
