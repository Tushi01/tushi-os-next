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

## BusyBox (userspace test binary, build-time fetch)

- What: BusyBox 1.37.0, the real upstream multi-call binary
  (ash + a small applet set, see
  `tests/linux-compat/busybox/busybox.config.fragment`), built
  static with musl-gcc and installed in the disk image as
  `/bin/busybox` for the Linux-compatibility applet proof
  (`/etc/busybox-test.sh`, M6 self-test, exit 48).
- Provenance: official tarball
  `https://busybox.net/downloads/busybox-1.37.0.tar.bz2`,
  SHA-256
  `3311dff32e746499f4df0d5df04d7eb396382d7e108bb9250e7b519b837043a4`
  (matches the upstream `.sha256` file), pinned and verified on
  every build by `tests/linux-compat/busybox/build-busybox.sh`.
  `BUSYBOX_TARBALL=/path` supplies a pre-fetched tarball for
  offline/CI caches; the checksum is still enforced.
- Not committed: no BusyBox source or binary is in this
  repository; fetch, extraction and build happen in
  `build/busybox-cache/` at build time. Corresponding source is
  the pinned upstream tarball above, rebuildable with the
  committed config fragment and build script.
- License: BusyBox is GPL-2.0-only. `make release` ships this
  file next to the images; anyone redistributing a built disk
  image containing `/bin/busybox` must comply with GPL-2.0 for
  that binary (source offer = the pinned tarball + fragment +
  build script above).
## GNU make/tar/gzip + curl (userspace test binaries, build-time fetch)

- What (SWARM2 track D + SWARM3 track F): unmodified upstream
  GNU make 4.4.1, GNU tar 1.35, GNU gzip 1.13 and curl 8.11.1,
  built static with musl-gcc and installed in the disk image
  as `/bin/make`, `/bin/tar`, `/bin/gzip`, `/bin/curl` for the
  Linux-compatibility tools proof (`/etc/tools-test.sh`, M6
  self-test, exit 54) and the verified-HTTPS proof
  (`/etc/curl-https-test.sh`, M17 boot scenario, exit 55).
  curl is built `--with-mbedtls` against Mbed TLS 3.6.2 (the
  M17 pin, next section) and without zlib/brotli/zstd/
  libpsl/libidn2/nghttp2 (HTTP/1.1 only).
- Provenance: official tarballs
  `https://ftp.gnu.org/gnu/make/make-4.4.1.tar.gz` (SHA-256
  `dd16fb1d67bfab79a72f5e8390735c49e3e8e70b4945a15ab1f81ddb78658fb3`),
  `https://ftp.gnu.org/gnu/tar/tar-1.35.tar.xz` (SHA-256
  `4d62ff37342ec7aed748535323930c7cf94acf71c3591882b26a7ea50f3edc16`),
  `https://ftp.gnu.org/gnu/gzip/gzip-1.13.tar.xz` (SHA-256
  `7454eb6935db17c6655576c2e1b0fabefd38b4d0936e0f87f48cd062ce91a057`),
  `https://curl.se/download/curl-8.11.1.tar.xz` (SHA-256
  `c7ca7db48b0909743eaef34250da02c19bc61d4f1dcedd6603f109409536ab56`),
  pinned from the official HTTPS downloads and verified on
  every build by `tests/linux-compat/tools/build-tools.sh`.
  `TOOLS_TARBALL_DIR=/path` supplies pre-fetched tarballs for
  offline/CI caches; the checksums are still enforced.
- CA bundle: Mozilla root certificates via curl.se caextract,
  `https://curl.se/ca/cacert-2026-12-03.pem` (113 certs,
  SHA-256
  `e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12`,
  pinned from the official `.sha256` sidecar, verified on
  every build), shipped as `/etc/ssl/certs/ca-certificates.crt`
  and compiled into curl as its default `--with-ca-bundle`.
  The certificate data is Mozilla's, MPL-2.0; not committed,
  fetched into `build/tools-cache/` like the tarballs.
- Not committed: no make/tar/gzip/curl source or binary is in
  this repository; fetch, extraction and build happen in
  `build/tools-cache/` at build time. Corresponding source is
  the pinned upstream tarballs above, rebuildable with the
  committed build script.
- Licenses: GNU make, GNU tar and GNU gzip are
  GPL-3.0-or-later; curl is under the curl license
  (MIT/X-derivate, copyright Daniel Stenberg and contributors;
  full text in the tarball `COPYING`). `make release` ships
  this file next to the images; anyone redistributing a built
  disk image containing these binaries must comply with
  GPL-3.0 for the GNU tools (source offer = the pinned
  tarballs + build script above) and retain the curl
  copyright/permission notice.

## git + zlib (userspace test binary, build-time fetch)

- What (SWARM3 track B): unmodified upstream git 2.47.1,
  built static with musl-gcc as a single binary (builtin
  subcommands only) and installed in the disk image as
  `/bin/git` for the Linux-compatibility git proof
  (`/etc/git-test.sh`, M6 self-test, exit 55). Declared
  minimal configuration: `NO_CURL` (no http/https
  transport), `NO_EXPAT`, `NO_OPENSSL`, `NO_GETTEXT`,
  `NO_ICONV`, `NO_PERL`, `NO_PYTHON`, `NO_TCLTK`,
  `NO_REGEX=NeedsStartEnd` (bundled regex; musl lacks
  `REG_STARTEND`); zlib 1.3.1 is the only linked
  dependency, built static from its pinned tarball.
  Templates and external dashed commands are not installed.
- Provenance: official tarballs
  `https://mirrors.edge.kernel.org/pub/software/scm/git/git-2.47.1.tar.xz`
  (SHA-256
  `f3d8f9bb23ae392374e91cd9d395970dabc5b9c5ee72f39884613cd84a6ed310`,
  cross-checked against the official
  `https://www.kernel.org/pub/software/scm/git/sha256sums.asc`)
  and
  `https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz`
  (SHA-256
  `9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23`),
  pinned and verified on every build by
  `tests/linux-compat/git/build-git.sh`.
  `GIT_TARBALL_DIR=/path` supplies pre-fetched tarballs for
  offline/CI caches; the checksums are still enforced.
- Not committed: no git/zlib source or binary is in this
  repository; fetch, extraction and build happen in
  `build/git-cache/` at build time. Corresponding source is
  the pinned upstream tarballs above, rebuildable with the
  committed build script.
- Licenses: git is GPL-2.0-only; zlib is under the zlib
  licence (copyright Jean-loup Gailly and Mark Adler; full
  text in the tarball `README`). `make release` ships this
  file next to the images; anyone redistributing a built
  disk image containing `/bin/git` must comply with
  GPL-2.0 for that binary (source offer = the pinned
  tarballs + build script above) and retain the zlib
  copyright/permission notice.

## glibc and system binaries (runtime, build-time only)

- What (SWARM track C + SWARM2 track E glibc2):
  `ld-linux-x86-64.so.2`, `libc.so.6`, `libpcre2-8.so.0`,
  `libacl.so.1`, `libselinux.so.1`, `libattr.so.1`,
  `libm.so.6`, `libnss_files.so.2`, `libgcc_s.so.1`
  (pthread_cancel unwind), the C.UTF-8 locale
  category files `/usr/lib/locale/C.utf8/LC_*`, and the
  unmodified system programs `/usr/bin/sed`, `/usr/bin/grep`,
  `/usr/bin/ls`, `/usr/bin/cat`, `/usr/bin/cp`,
  `/usr/bin/mkdir`, `/usr/bin/rm`, `/usr/bin/head`,
  `/usr/bin/wc` and `/usr/bin/mawk` are copied from the
  build host (Ubuntu 24.04, glibc 2.39) into `build/` and
  the TushiFS disk image (`/lib64/`,
  `/lib/x86_64-linux-gnu/`, `/usr/lib/locale/C.utf8/`,
  `/bin/*-sys`) at build time by the Makefile (`GLIBC_*`
  paths configurable). Test applications in
  `tests/linux-compat/glibc/` are compiled with the host gcc
  against the host glibc.
- Not committed: no glibc/system binary or source is in this
  repository; a build without the host files fails loudly
  with install instructions. `make glibc-verify` checks the
  copies are byte-identical to the host files.
- Licenses: glibc (ld-linux + libc.so.6 + libm +
  libgcc_s (GCC runtime, GPL-3.0-or-later with runtime
  exception) +
  libnss_files + locale data) is LGPL-2.1-or-later; libacl
  and libattr are LGPL-2.1-or-later; libselinux is public
  domain; libpcre2 is BSD-3-Clause; GNU sed, GNU grep and
  GNU coreutils (ls/cat/cp/mkdir/rm/head/wc) are
  GPL-3.0-or-later; mawk is GPL-2.0-only. Redistributing a
  built disk image therefore redistributes those binaries
  under their respective licenses: keep this notice with
  the image (`make release` ships this file next to the
  images) and honour the corresponding source-availability
  obligations of the LGPL/GPL components (sources are the
  unmodified Ubuntu 24.04 packages libc6, libacl1,
  libattr1, sed, grep, coreutils, mawk).

## CPython 3.12.12 (userspace test binary, build-time fetch)

- What: the real CPython interpreter (`/bin/python3` in the
  disk image) plus a stdlib subset
  (`/usr/lib/python312.zip`, stored zip, file list in
  `tests/linux-compat/python/stdlib-files.txt`), built
  musl-static with essential extension modules built in
  (`tests/linux-compat/python/Setup.local`; no dlopen, no
  OpenSSL/ctypes/zlib — declared in
  `docs/LINUX_APPLICATION_MATRIX.md`) by
  `tests/linux-compat/python/build-python.sh`.
- Provenance: official tarball
  `https://www.python.org/ftp/python/3.12.12/Python-3.12.12.tgz`,
  SHA-256
  `487c908ddf4097a1b9ba859f25fe46d22ccaabfb335880faac305ac62bffb79b`
  pinned in the build script and verified on every build,
  together with the official MD5
  `4fcf63eed7dd8dd3f0d00cfd5921a681` published on
  `https://www.python.org/downloads/release/python-31212/`.
  `PYTHON_TARBALL=/path` supplies a pre-fetched tarball for
  offline/CI caches; both checksums are still enforced.
- Not committed: no CPython source or binary is in this
  repository; fetch, extraction and build happen in
  `build/python-cache/` at build time.
- License: Python Software Foundation License (PSF License
  Agreement, permissive; full text in the fetched tarball
  `LICENSE`). `make release` ships this file next to the
  images; redistribution of a built disk image containing
  `/bin/python3` and the stdlib zip must retain the PSF
  copyright/license notice, which this entry records. The
  self-test script `tests/linux-compat/python/selftest.py`
  is ours.

Everything else in the tree (kernel, bootloader, ld-tushi,
libtushilinux, drivers, apps) is original code under the
repository LICENSE (GPL-3.0).

## Mbed TLS 3.6.2 (TLS test application, build-time fetch)

- What: the TLS client library statically linked into
  `/bin/musl-tls` (M17) and `/bin/curl` (SWARM3 track F) in
  the disk image, built musl-static
  from the official tarball
  `https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.2/mbedtls-3.6.2.tar.bz2`,
  sha256
  `8b54fb9bcf4d5a7078028e0520acddefb7900b3e66fec7f7175bb5b7d85ccdca`
  pinned and verified on every build by
  `tests/linux-compat/tls/fetch.sh` into `build/tls-src/`.
  No Mbed TLS source or binary is committed.
- License: dual Apache-2.0 OR GPL-2.0-or-later; this project
  takes it under **Apache-2.0**. The full license text ships in
  the fetched tarball (`LICENSE`); this notice covers the
  statically linked binary in the disk image.
- Test CA: generated at build time in `build/m17-tls/` by the
  Makefile (openssl), certificate embedded in `musl-tls` and
  shipped in the image as `/etc/ssl/certs/tushi-test-ca.crt`
  (public cert only, NOT in the default Mozilla bundle; curl
  trusts it only via explicit `--cacert` in the harness
  proof), key used by the boot harness to sign the peer's
  server certificates. It is a test fixture only, never a
  production trust anchor, and is not committed.
## libwayland-client + libffi (vendored, test client only)

- What: upstream wayland 1.22.0 client library sources and
  libffi 3.4.4 x86_64 subset, vendored unmodified under
  `tests/compat/linux/wayland-client/` (provenance, archive
  SHA-256, generated protocol files and local build-config
  headers documented in that directory's README.md), built
  static with musl-gcc into `/bin/musl-wayland-real` on the
  disk image. xdg-shell protocol code generated from
  wayland-protocols 1.32 with wayland-scanner 1.22.0.
- Licenses: wayland and wayland-protocols are MIT
  (`COPYING.wayland`, `COPYING.wayland-protocols` in the
  vendored directory); libffi is MIT-style
  (`LICENSE.libffi` there).

## Cairo/fontconfig graphics stack + DejaVu (test app, build-time fetch)

- What (SWARM3 track C, GTK-prep): real upstream cairo
  1.16.0, pixman 0.42.2, fontconfig 2.15.0, freetype
  2.13.3, expat 2.6.4, libpng 1.6.43 and zlib 1.3.1 built
  musl-static and statically linked into `/bin/cairo-test`
  in the disk image, plus the real `DejaVuSans.ttf` from
  DejaVu fonts 2.37 installed as
  `/usr/share/fonts/DejaVuSans.ttf`. Feature surface:
  cairo image/PNG/FreeType/fontconfig backends only (no
  Xlib/XCB/GL/PDF/PS/SVG/gobject), freetype without
  harfbuzz/brotli/bzip2, fontconfig on expat (no libxml2).
  `/etc/fonts/fonts.conf` in the image is our own minimal
  config (`tests/linux-compat/cairo/fonts.conf`).
- Provenance: official tarballs, SHA-256 pinned from the
  official HTTPS downloads and verified on every build by
  `tests/linux-compat/cairo/build-cairo.sh` into
  `build/cairo-cache/`:
  `https://www.cairographics.org/releases/cairo-1.16.0.tar.xz`
  (`5e7b29b3f113ef870d1e3ecf8adf21f923396401604bda16d44be45e66052331`),
  `https://www.cairographics.org/releases/pixman-0.42.2.tar.gz`
  (`ea1480efada2fd948bc75366f7c349e1c96d3297d09a3fe62626e38e234a625e`),
  `https://www.freedesktop.org/software/fontconfig/release/fontconfig-2.15.0.tar.xz`
  (`63a0658d0e06e0fa886106452b58ef04f21f58202ea02a94c39de0d3335d7c0e`),
  `https://download.savannah.gnu.org/releases/freetype/freetype-2.13.3.tar.xz`
  (`0550350666d427c74daeb85d5ac7bb353acba5f76956395995311a9c6f063289`),
  `https://github.com/libexpat/libexpat/releases/download/R_2_6_4/expat-2.6.4.tar.xz`
  (`a695629dae047055b37d50a0ff4776d1d45d0a4c842cf4ccee158441f55ff7ee`),
  `https://download.sourceforge.net/libpng/libpng-1.6.43.tar.xz`
  (`6a5ca0652392a2d7c9db2ae5b40210843c0bbc081cbd410825ab00cc59f14a6c`),
  `https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz`
  (fallback `https://zlib.net/fossils/zlib-1.3.1.tar.gz`;
  `9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23`),
  `https://github.com/dejavu-fonts/dejavu-fonts/releases/download/version_2_37/dejavu-fonts-ttf-2.37.zip`
  (`7576310b219e04159d35ff61dd4a4ec4cdba4f35c00e002a136f00e96a908b0a`;
  the extracted `DejaVuSans.ttf` itself is pinned at
  `7da195a74c55bef988d0d48f9508bd5d849425c1770dba5d7bfc6ce9ed848954`).
  `CAIRO_TARBALL_DIR=/path` supplies pre-fetched tarballs
  for offline/CI caches; checksums are still enforced.
  Versions are the newest whose tarballs still ship an
  autotools configure (newer cairo/pixman/fontconfig are
  meson-only and meson/ninja are not in the CI toolchain);
  that pinning reason is declared, these are not claimed
  to be the latest upstream releases.
- Not committed: no cairo/pixman/fontconfig/freetype/
  expat/libpng/zlib/DejaVu source, binary or font is in
  this repository; fetch, extraction and build happen in
  `build/cairo-cache/` at build time. Corresponding source
  is the pinned upstream tarballs above, rebuildable with
  the committed build script. Host build tools beyond the
  musl toolchain: pkg-config, gperf (fontconfig generates
  `fcobjshash.h` with it), unzip; CI installs them and the
  script fails loudly if they are missing.
- Licenses: cairo is LGPL-2.1-or-later OR MPL-1.1 (this
  project takes it under **LGPL-2.1**); pixman is MIT;
  fontconfig is MIT-like (HPND, see its `COPYING`);
  freetype is FTL OR GPL-2.0-or-later (taken under
  **FTL**); expat is MIT; libpng is under the PNG
  Reference Library License version 2; zlib is under the
  zlib licence; DejaVu fonts are under the permissive
  DejaVu licence (`LICENSE` in the pinned zip). Full
  texts ship in the fetched tarballs. `make release`
  ships this file next to the images; anyone
  redistributing a built disk image containing
  `/bin/cairo-test` or the DejaVu font must comply with
  those licences (source offer = the pinned tarballs +
  build script above, LGPL obligations for cairo).
