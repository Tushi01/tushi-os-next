# Third-party components

## musl libc (runtime, build-time only)

- What: `ld-musl-x86_64.so.1` / `libc.so` copied from the host
  musl toolchain (Debian/Ubuntu package `musl-tools`, musl
  1.2.4) into `build/` and the TushiFS disk image `/lib` at
  build time by the Makefile (`MUSL_CC`/`MUSL_LIBC` configurable).
  Test applications in `tests/compat/linux/musl/` are compiled
  with `musl-gcc` (static, dynamic, static-PIE).
- Not committed: no musl binary or source is in this repository;
  a build without the toolchain fails loudly with install
  instructions (`sudo apt-get install -y musl-tools`).
- License: musl is MIT-licensed (Copyright © 2005-2020 Rich
  Felker, et al.). The MIT license text ships with the musl
  distribution / toolchain package; redistribution of the built
  disk image must retain the musl copyright and permission
  notice for the included libc.so/ld-musl binary.

Everything else in the tree (kernel, bootloader, ld-tushi,
libtushilinux, drivers, apps) is original code under the
repository LICENSE (GPL-3.0).
