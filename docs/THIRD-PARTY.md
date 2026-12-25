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

Everything else in the tree (kernel, bootloader, ld-tushi,
libtushilinux, drivers, apps) is original code under the
repository LICENSE (GPL-3.0).
