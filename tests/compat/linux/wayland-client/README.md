# Vendored libwayland-client + libffi (WAYLAND2 track)

Real upstream client library, built static with the musl
toolchain and linked into `tests/compat/linux/musl/
musl_wayland_real.c` (`/bin/musl-wayland-real`). No upstream
source file is modified; the only local files are the two
build-config headers (`config.h`, `libffi/fficonfig.h`, the
equivalents of what meson/autotools would generate for
Linux/x86_64) and the generated protocol files below.

## Provenance (pinned)

| Component | Version | Source archive | SHA-256 of archive |
|-----------|---------|----------------|--------------------|
| wayland | 1.22.0 | gitlab.freedesktop.org/wayland/wayland/-/archive/1.22.0/wayland-1.22.0.tar.gz | bbca9c906a8fb8992409ebf51812f19e2a784b2c169d4b784cdd753b4bb448ef |
| wayland-protocols | 1.32 | gitlab.freedesktop.org/wayland/wayland-protocols/-/archive/1.32/wayland-protocols-1.32.tar.gz | 444b5d823ad0163dfe505c97ea1a0689ca7e2978a87cf59b03f06573b87db260 |
| libffi | 3.4.4 | github.com/libffi/libffi/releases/download/v3.4.4/libffi-3.4.4.tar.gz | d66c56ad259a82cf2a9dfc408b32bf5da52371500b84745f7fb8b645712df676 |

Why vendored: the musl toolchain (musl-tools) ships no
libwayland and no libffi, and CI installs neither
libwayland-dev nor a musl libffi. Vendoring the pinned
sources keeps the build offline and reproducible, the same
reasoning as the BusyBox/Lua/SQLite fixtures. libffi is
required by upstream `connection.c` (listener dispatch via
`ffi_call`); only the x86_64 SysV `ffi_call` path is
compiled (`ffi64.c`, `unix64.S`, `prep_cif.c`, `types.c`;
`ffiw64.c`/`win64.S` are linked only because upstream
`ffi_call` references the EFI64/GNUW64 entry point),
closure allocation is garbage-collected out at link time
(`--gc-sections`) and never exercised.

## Files

- `src/wayland-client.c`, `src/connection.c`,
  `src/wayland-util.c`, `src/wayland-os.c` (+ private
  headers): unmodified wayland 1.22.0 client library.
- `include/wayland-client*.h`, `include/wayland-util.h`:
  unmodified public headers. `include/wayland-version.h`
  generated from `wayland-version.h.in` (1.22.0).
- `include/wayland-client-protocol.h`,
  `src/wayland-protocol.c`: generated with wayland-scanner
  1.22.0 from `protocol/wayland.xml` (client-header /
  private-code).
- `include/xdg-shell-client-protocol.h`,
  `src/xdg-shell-protocol.c`: generated with
  wayland-scanner 1.22.0 from wayland-protocols 1.32
  `stable/xdg-shell/xdg-shell.xml`.
- `libffi/`: unmodified libffi 3.4.4 x86_64 subset above;
  `include/ffi.h` generated from `ffi.h.in`
  (TARGET=X86_64, HAVE_LONG_DOUBLE=1,
  FFI_EXEC_TRAMPOLINE_TABLE=0), `include/ffitarget.h`
  unmodified.
- `config.h`, `libffi/fficonfig.h`: local build config
  (Linux/x86_64 feature defines only).

## Licenses

- wayland: MIT, see `COPYING.wayland`.
- wayland-protocols: MIT, see `COPYING.wayland-protocols`.
- libffi: MIT-style, see `LICENSE.libffi`.

This proves a real libwayland client against the subset
server in `compositor/wayland_server.c` (docs/WAYLAND.md).
It is not a GTK/Qt/Firefox claim: no toolkit is vendored
or tested.
