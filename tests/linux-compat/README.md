# Linux compatibility application tests

Real third-party Linux programs run on Tushi OS NEXT, one named
app at a time (see `docs/LINUX_APPLICATION_MATRIX.md` for the
pass/fail matrix; no generic "Linux compatible" claim).

- `busybox/` — BusyBox 1.37.0 (official tarball, pinned
  SHA-256, GPL-2.0-only, see `docs/THIRD-PARTY.md`) built
  static with musl-gcc. `build-busybox.sh` fetches/verifies/
  builds into the build cache (nothing committed);
  `busybox.config.fragment` is the applet config;
  `busybox-test.sh` is the in-guest applet proof run by the M6
  kernel self-test (`/bin/busybox sh /etc/busybox-test.sh`,
  exit 48, `COMPAT-BUSYBOX-OK`).
- `tools/` — real upstream GNU make 4.4.1, GNU tar 1.35, GNU
  gzip 1.13 (GPL-3.0-or-later) and curl 8.11.1 (curl licence,
  TLS via mbedTLS 3.6.2 M17 pin + Mozilla CA bundle pinned),
  pinned tarballs + SHA-256, built static
  with musl-gcc by `build-tools.sh` into the build cache
  (nothing committed; see `docs/THIRD-PARTY.md`).
  `tools-test.sh` is the in-guest proof run by the M6 kernel
  self-test (`/bin/busybox sh /etc/tools-test.sh`, exit 54,
  `COMPAT-TOOLS-OK`): make builds a real Makefile with ash
  recipes, tar+gzip round-trip byte-exact, curl fetches over
  loopback HTTP from the one-shot harness `tools_httpd.c`.
  `curl-https-test.sh` is the verified-HTTPS proof run in the
  M17 boot scenario (`/bin/busybox sh /etc/curl-https-test.sh`,
  exit 55) against the local TLS peer: GET 200 exact body with
  the build-time test CA via `--cacert`, wrong-host /
  untrusted-CA / default-Mozilla-bundle-vs-test-CA rejected
  (exit 60). Real internet/slirp egress NOT TESTED.
- `git/` — real upstream git 2.47.1 (GPL-2.0-only) + zlib
  1.3.1 (zlib licence), pinned tarballs + SHA-256, built
  static with musl-gcc by `build-git.sh` into the build
  cache (nothing committed; see `docs/THIRD-PARTY.md`).
  Declared minimal config: single binary, builtin
  subcommands only, `NO_CURL`/`NO_EXPAT`/`NO_OPENSSL`/
  `NO_GETTEXT`/`NO_PERL`/`NO_PYTHON`/`NO_TCLTK`.
  `git-test.sh` is the in-guest proof run by the M6 kernel
  self-test (`/bin/busybox sh /etc/git-test.sh`, exit 55,
  `COMPAT-GIT-OK`): init/config/add/commit/log/status/
  diff/branch/checkout/merge/fsck on a real TushiFS
  repository, https clone honestly refused.
