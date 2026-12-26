#!/usr/bin/env python3
"""Shrink the stripped CPython binary under the TushiFS max
file size ((12+1024)*4096 = 4,243,456 B) by removing the
whole pages of the `initial` runtime-state copy from the
file image.

Why this is safe, and its one declared cost: CPython keeps
two identical copies of the statically-initialized runtime
state: `_PyRuntime` (live) and `static const initial` in
Python/pystate.c, the latter read ONLY when the runtime is
re-initialized after Py_Finalize() in the same process.
Our interpreter is a single-run process (subprocess uses
fork+exec), so `initial` is never read. This script
verifies the two copies are byte-identical in the built
binary, then splits the RW PT_LOAD around the whole pages
inside `initial`: the first segment's memsz covers the
removed pages (zero-filled by the loader), a second
PT_LOAD (reusing the PT_GNU_RELRO header, which only
asked the host loader to mprotect .data.rel.ro read-only
after relocations -- a static binary has none, and Tushi
maps it RW anyway) maps the rest at its original vaddr.
Declared cost: Py_Finalize()+Py_Initialize() in-process
re-initialization would read zeros instead of `initial`
and must not be used; normal single-run execution is
unaffected (host smoke + M6 boot self-test prove it).

Usage: shrink_python.py <unstripped-python> <stripped-binary>
The stripped binary is rewritten in place. Any unexpected
layout is a loud failure, never a silent pass-through.
"""
import struct
import subprocess
import sys

PAGE = 4096
PT_LOAD = 1
PT_GNU_RELRO = 0x6474E552


def fail(msg):
    sys.exit(f"shrink_python: FAIL {msg}")


def symbols(path):
    out = subprocess.run(["nm", "-S", path], capture_output=True,
                         text=True)
    if out.returncode != 0:
        fail(f"nm {path}: {out.stderr.strip()}")
    found = {}
    for line in out.stdout.splitlines():
        parts = line.split()
        if len(parts) == 4 and parts[3] in ("initial", "_PyRuntime"):
            found[parts[3]] = (int(parts[0], 16), int(parts[1], 16))
    if set(found) != {"initial", "_PyRuntime"}:
        fail(f"symbols initial/_PyRuntime not found uniquely: {found}")
    return found


def main():
    unstripped, binary = sys.argv[1], sys.argv[2]
    syms = symbols(unstripped)
    init_addr, init_size = syms["initial"]
    rt_addr, rt_size = syms["_PyRuntime"]
    if init_size != rt_size:
        fail(f"initial size {init_size} != _PyRuntime {rt_size}")

    data = bytearray(open(binary, "rb").read())
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        fail("not ELF64 little-endian")
    e_phoff = struct.unpack_from("<Q", data, 32)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 54)
    phdrs = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, p_flags = struct.unpack_from("<II", data, off)
        p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = \
            struct.unpack_from("<QQQQQQ", data, off + 8)
        phdrs.append([off, p_type, p_flags, p_offset, p_vaddr,
                      p_paddr, p_filesz, p_memsz, p_align])
    if any(p[1] == 3 for p in phdrs):  # PT_INTERP
        fail("binary has PT_INTERP (not static)")

    seg = None
    for p in phdrs:
        if p[1] == PT_LOAD and p[2] & 2 and \
                p[4] <= init_addr < p[4] + p[7]:
            if seg is not None:
                fail("initial in multiple RW PT_LOADs")
            seg = p
    if seg is None:
        fail("initial not inside an RW PT_LOAD")
    relro = [p for p in phdrs if p[1] == PT_GNU_RELRO]
    if len(relro) != 1:
        fail(f"expected one PT_GNU_RELRO header, got {len(relro)}")
    relro = relro[0]

    _, _, _, seg_off, seg_vaddr, _, seg_filesz, seg_memsz, _ = seg
    init_off = seg_off + (init_addr - seg_vaddr)
    rt_off = seg_off + (rt_addr - seg_vaddr)
    if data[init_off:init_off + init_size] != \
            data[rt_off:rt_off + rt_size]:
        fail("initial and _PyRuntime copies differ; refusing")

    start_page = (init_off + PAGE - 1) // PAGE * PAGE
    end_page = (init_off + init_size) // PAGE * PAGE
    removed = end_page - start_page
    if removed <= 0:
        fail("no whole pages inside initial to remove")
    if end_page > seg_off + seg_filesz:
        fail("initial extends past segment filesz")

    new = bytearray(data[:start_page] + data[end_page:])
    # First RW segment: file content up to start_page, memory
    # extends over the removed pages up to the second segment.
    struct.pack_into("<Q", new, seg[0] + 32, start_page - seg_off)
    struct.pack_into("<Q", new, seg[0] + 40, end_page - seg_off)
    # Second RW segment (ex-PT_GNU_RELRO): the rest of the
    # original segment at its original vaddr, file content
    # shifted earlier by `removed` bytes (page multiple, so
    # vaddr/offset congruence is preserved).
    seg2_vaddr = seg_vaddr + (end_page - seg_off)
    struct.pack_into("<II", new, relro[0], PT_LOAD, 6)
    struct.pack_into("<QQQQQQ", new, relro[0] + 8,
                     start_page, seg2_vaddr, seg2_vaddr,
                     seg_filesz - (end_page - seg_off),
                     seg_memsz - (end_page - seg_off), PAGE)
    # Section headers are invalid after the shift; drop them
    # (loaders use program headers; symbols already stripped).
    struct.pack_into("<Q", new, 40, 0)   # e_shoff
    struct.pack_into("<H", new, 60, 0)   # e_shnum
    struct.pack_into("<H", new, 62, 0)   # e_shstrndx

    with open(binary, "wb") as f:
        f.write(new)
    print(f"shrink_python: removed {removed} B of `initial` "
          f"pages; {len(data)} -> {len(new)} B")


if __name__ == "__main__":
    main()
