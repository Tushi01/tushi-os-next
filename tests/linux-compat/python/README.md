# CPython musl static (SWARM2 track C)

Real upstream CPython, built musl-static from the pinned
official source and run in the M6 self-test on every boot:

| App | Version | License | Source |
|---|---|---|---|
| CPython interpreter (`/bin/python3`) | 3.12.12 | PSF License | python.org tarball, sha256 + official MD5 pinned |
| Stdlib subset (`/usr/lib/python312.zip`) | 3.12.12 | PSF License | same tarball, `stdlib-files.txt` list, stored zip of hash-based .pyc |

- `build-python.sh <bin> <zip> <cache>` downloads (or reuses
  a checksum-verified cache; `PYTHON_TARBALL=` for offline
  caches, checksums still enforced), verifies sha256 and
  the official python.org MD5, extracts into
  `build/python-cache/` (gitignored; nothing third-party is
  committed), cross-configures for `x86_64-linux-musl`
  (native configure trips on the host multiarch triplet;
  `PKG_CONFIG=/bin/false` keeps glibc zlib/libffi/OpenSSL
  out of the musl build) and builds with
  `musl-gcc -Oz -static -Wl,--gc-sections`, stripped
  (full LTO measured bigger and far slower, not used).
  A blocked download or a host build-python that is not
  3.12 fails the build loudly, never a skip.
- Modules: essential extension modules built in via the
  committed `Setup.local` (`math`, `_json`, `_struct`,
  `_random`, `_bisect`, `_heapq`, `_queue`,
  `_contextvars`, `binascii`, built-in hashlib hashes
  `_md5/_sha1/_sha2/_sha3/_blake2`, `fcntl`, `select`,
  `_socket`, `_posixsubprocess`). **No dlopen**: a static
  musl binary cannot load `.so` extensions, so C extension
  modules outside the built-in set are unavailable by
  design (declared). Also absent, declared: `_ssl`/`_hashlib`
  (no OpenSSL for musl; `hashlib` uses the built-in hashes),
  `_ctypes` (no libffi), `zlib`/`_bz2`/`_lzma` (no musl
  libs — the stdlib zip is therefore stored, not deflated),
  `_decimal`, `pyexpat`/`_elementtree`, `unicodedata`, CJK
  codecs (size: TushiFS max file 4,243,456 B;
  `-Oz`, no unwind tables), `_sqlite3`, `_tkinter`,
  `_curses`, `readline`, `_dbm`, `_uuid`,
  `_multiprocessing`, `_asyncio`, and for size also
  `array`, `cmath`, `_csv`, `_pickle`, `_opcode`, `mmap`,
  `resource`, `termios`, `grp`, `_datetime` (shipped
  `datetime.py` uses the pure-Python `_pydatetime`
  fallback), plus bootstrap extras
  `_tracemalloc`, `_typing`, `pwd`.
- Stdlib: only the `stdlib-files.txt` subset ships, as
  `/usr/lib/python312.zip` (stored hash-based `.pyc`, no
  source compile at import), found through the compiled-in
  `--prefix=/usr` `sys.path` with no environment variables.
  The real `Lib/os.py` also ships as
  `/usr/lib/python3.12/os.py` and an empty
  `/usr/lib/python3.12/lib-dynload/` directory exists:
  CPython getpath requires those landmarks to accept the
  prefix/exec_prefix (the frozen `os` still wins).
  Frozen modules (`os`, `io`, `codecs`, `abc`, `stat`,
  `posixpath`, `importlib.util/machinery`, `runpy`,
  `zipimport`, `site`) are compiled into the binary.
  Importing anything outside the subset raises
  `ModuleNotFoundError` honestly. No `pip`/`ensurepip`,
  no venv.
- Run: kernel M6 self-test spawns
  `/bin/python3 /usr/share/python/selftest.py` (exit 54,
  markers `PYTHON-CORE-OK`, `PYTHON-JSON-RE-OK`,
  `PYTHON-OS-IO-OK`, `PYTHON-STDLIB-OK`,
  `PYTHON-SUBPROCESS-OK`, `PYTHON-APP-OK`, then kernel
  `COMPAT-PYTHON-OK`). The script asserts exact values for
  str/list/dict/set/classes/generators, `json`, `re`,
  `os`/`sys`/`io` file I/O on TushiFS, `math`, `hashlib`
  (sha256/md5/sha1 exact digests), `random` (seeded exact
  sequence), `datetime`, `collections`, and `subprocess`
  fork+exec of `/bin/busybox echo` with captured stdout.
- Size: stripped binary 4,170,192 B, stdlib zip
  1,512,246 B (69 files), each under the TushiFS max file
  size 4,243,456 B and the kernel `EXEC_IMAGE_MAX`
  4 MiB (kernel/process.c). The binary only fits after
  `shrink_python.py` removes the whole pages of CPython's
  `initial` runtime-state copy (a byte-identical duplicate
  of `_PyRuntime`, read only on in-process
  Py_Finalize()+Py_Initialize() re-initialization, which a
  single-run interpreter never does — declared cost in
  that script; the RW PT_LOAD is split around the removed
  pages, zero-filled by the loader). Without it the
  binary is 4,624,848 B and does not fit TushiFS v1
  (no double-indirect block).
- Build-time gate: `make python-verify` (prerequisite of
  the disk image) asserts static x86-64 ELF (no PT_INTERP /
  PT_DYNAMIC) and that binary + zip each fit the TushiFS
  kernel EXEC_IMAGE_MAX (4 MiB) / TushiFS max file size.
- Guided kernel fixes (flagged hotspots): main-thread
  stack 32 KiB -> 256 KiB (`kernel/process.c`
  USER_STACK_PAGES; CPython overflowed 32 KiB in startup)
  and per-process frame tracking reuses freed slots
  (`proc_track`; mmap/munmap churn exhausted the 8192
  slots and CPython got ENOMEM with frames actually
  free) and exec-scratch warmup also probes +2 MiB
  (first >2 MiB main image retained 1 kernel PT frame
  that M6 accounting reported as a leak). Disk image
  16 -> 32 MiB (Makefile; CPython
  binary+zip filled the 16 MiB image).
- Results/limitations: `docs/LINUX_APPLICATION_MATRIX.md`;
  licenses: `docs/THIRD-PARTY.md`.
