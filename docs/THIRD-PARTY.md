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
- License: musl is MIT-licensed. The full MIT text is below;
  `make release` ships this file (and the repository LICENSE)
  next to the images, so redistribution of the built disk
  image retains the musl copyright and permission notice for
  the included libc.so/ld-musl binary.

```
Copyright © 2005-2020 Rich Felker, et al.

Permission is hereby granted, free of charge, to any person obtaining
a copy of this software and associated documentation files (the
"Software"), to deal in the Software without restriction, including
without limitation the rights to use, copy, modify, merge, publish,
distribute, sublicense, and/or sell copies of the Software, and to
permit persons to whom the Software is furnished to do so, subject to
the following conditions:

The above copyright notice and this permission notice shall be
included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
```

## Lua 5.4.8 (test application, build-time fetch)

- What: the real Lua interpreter (`/bin/lua` in the disk
  image), built musl-static from the official tarball
  `https://www.lua.org/ftp/lua-5.4.8.tar.gz`, sha256
  `4f18ddae154e793e46eeab727c59ef1c0c0c2b744e7b94219710d76f530629ae`
  (official lua-l release announcement), fetched and
  verified by `tests/linux-compat/apps/fetch.sh` into
  `build/apps-src/`. No Lua source or binary is committed.
- License: MIT (Lua.org / PUC-Rio). The Lua license is the
  MIT text above with copyright
  `Copyright (C) 1994-2025 Lua.org, PUC-Rio`; the full
  text ships in the fetched tarball (`doc/readme.html`)
  and this notice covers the binary in the disk image.

## SQLite 3.50.4 (test applications, build-time fetch)

- What: the real SQLite CLI (`/bin/sqlite3`) and an
  amalgamation test harness (`/bin/sqlite-test`), built
  musl-static from the official amalgamation
  `https://www.sqlite.org/2025/sqlite-amalgamation-3500400.zip`,
  zip sha256
  `1d3049dd0f830a025a53105fc79fd2ab9431aea99e137809d064d8ee8356b032`,
  `sqlite3.c` sha3-256
  `9145255e83da6529e70121ee4d7a4c88fe83ca4511da0c9ed13d10842df36782`
  (official release log), fetched and verified by
  `tests/linux-compat/apps/fetch.sh` into
  `build/apps-src/`. No SQLite source or binary is
  committed; the test harness
  `tests/linux-compat/apps/sqlite_test.c` is ours.
- License: SQLite is in the public domain ("The author
  disclaims copyright to this source code"); no notice is
  required, this entry records provenance anyway.

Everything else in the tree (kernel, bootloader, ld-tushi,
libtushilinux, drivers, apps) is original code under the
repository LICENSE (GPL-3.0).
