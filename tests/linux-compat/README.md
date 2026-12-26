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
