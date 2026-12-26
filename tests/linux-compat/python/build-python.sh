#!/bin/sh
# Build real CPython (pinned official release) as a static
# musl binary + stdlib-subset zip for Tushi OS NEXT
# (SWARM2 track C). No CPython source or binary is committed:
# the official tarball is fetched into the build cache,
# verified against the pinned SHA-256 and the official MD5
# from https://www.python.org/downloads/release/python-31212/
# (MD5 4fcf63eed7dd8dd3f0d00cfd5921a681 for the .tgz),
# extracted there, configured cross for x86_64-linux-musl
# with the committed Setup.local module set, and built with
# musl-gcc -static. CPython is PSF-licensed; see
# docs/THIRD-PARTY.md.
#
# Usage: build-python.sh <output-binary> <output-stdlib-zip>
#                        <output-os-landmark> <cache-dir>
# The landmark is the real Lib/os.py, installed as
# /usr/lib/python3.12/os.py: CPython getpath only accepts
# the compiled-in prefix /usr (and thus finds
# /usr/lib/python312.zip) when that landmark file exists;
# the frozen os module still wins at import time.
# Env:   MUSL_CC         musl compiler (default musl-gcc)
#        PYTHON_TARBALL  pre-fetched tarball instead of
#                        downloading (still checksum-verified;
#                        offline/CI caches)
#        PYTHON_URL      download URL override (checksum
#                        still pinned)
#        BUILD_PYTHON    host python 3.12 for the cross build
#                        (freeze steps; default: python3.12,
#                        else python3 if it is 3.12)
#        JOBS            parallel make jobs (default nproc)
set -eu

PY_VERSION=3.12.12
PY_SHA256=487c908ddf4097a1b9ba859f25fe46d22ccaabfb335880faac305ac62bffb79b
PY_MD5=4fcf63eed7dd8dd3f0d00cfd5921a681
PY_URL=${PYTHON_URL:-https://www.python.org/ftp/python/$PY_VERSION/Python-$PY_VERSION.tgz}
MUSL_CC=${MUSL_CC:-musl-gcc}
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 2)}

OUT_BIN=$1
OUT_ZIP=$2
OUT_LANDMARK=$3
CACHE=$4
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
SRC=$CACHE/Python-$PY_VERSION
TARBALL=$CACHE/Python-$PY_VERSION.tgz
STAMP=$CACHE/.built-$PY_VERSION

command -v "$MUSL_CC" >/dev/null 2>&1 || {
    echo "ERROR: $MUSL_CC not found. CPython needs the musl" >&2
    echo "toolchain: sudo apt-get install -y musl-tools" >&2
    exit 1
}
# Cross build needs a host python of the same minor version
# (3.12) for freeze/generate steps; Ubuntu 24.04 python3 is
# 3.12. A different minor is a loud failure, never a guess.
if [ -z "${BUILD_PYTHON:-}" ]; then
    if command -v python3.12 >/dev/null 2>&1; then
        BUILD_PYTHON=python3.12
    else
        BUILD_PYTHON=python3
    fi
fi
"$BUILD_PYTHON" -c 'import sys; sys.exit(0 if sys.version_info[:2] == (3, 12) else 1)' || {
    echo "ERROR: build python must be 3.12 (got:" >&2
    "$BUILD_PYTHON" --version >&2 || true
    echo "set BUILD_PYTHON=/path/to/python3.12)" >&2
    exit 1
}
mkdir -p "$CACHE" "$(dirname -- "$OUT_BIN")" "$(dirname -- "$OUT_ZIP")" "$(dirname -- "$OUT_LANDMARK")"
# Absolutize outputs: the build cd's into the source tree.
OUT_BIN=$(CDPATH= cd -- "$(dirname -- "$OUT_BIN")" && pwd)/$(basename -- "$OUT_BIN")
OUT_ZIP=$(CDPATH= cd -- "$(dirname -- "$OUT_ZIP")" && pwd)/$(basename -- "$OUT_ZIP")
OUT_LANDMARK=$(CDPATH= cd -- "$(dirname -- "$OUT_LANDMARK")" && pwd)/$(basename -- "$OUT_LANDMARK")
CACHE=$(CDPATH= cd -- "$CACHE" && pwd)
SRC=$CACHE/Python-$PY_VERSION
TARBALL=$CACHE/Python-$PY_VERSION.tgz
STAMP=$CACHE/.built-$PY_VERSION

if [ -n "${PYTHON_TARBALL:-}" ]; then
    cp "$PYTHON_TARBALL" "$TARBALL"
elif [ ! -f "$TARBALL" ]; then
    echo "python: fetching $PY_URL"
    if command -v curl >/dev/null 2>&1; then
        curl -fsSL --retry 3 -o "$TARBALL.tmp" "$PY_URL"
    elif command -v wget >/dev/null 2>&1; then
        wget -q -O "$TARBALL.tmp" "$PY_URL"
    else
        echo "ERROR: need curl or wget to fetch CPython, or set" >&2
        echo "PYTHON_TARBALL=/path/to/Python-$PY_VERSION.tgz" >&2
        exit 1
    fi
    mv "$TARBALL.tmp" "$TARBALL"
fi

# Pinned checksums, verified on every build (cached or fresh):
# sha256 pinned here, MD5 is the official python.org value.
echo "$PY_SHA256  $TARBALL" | sha256sum -c - >/dev/null || {
    echo "ERROR: $TARBALL sha256 mismatch (expected" >&2
    echo "$PY_SHA256); refusing unverified source." >&2
    exit 1
}
echo "$PY_MD5  $TARBALL" | md5sum -c - >/dev/null || {
    echo "ERROR: $TARBALL md5 mismatch vs official python.org" >&2
    echo "value $PY_MD5; refusing unverified source." >&2
    exit 1
}

# Rebuild only when the recipe inputs changed: stamp holds a
# hash of this script + Setup.local + stdlib list + compiler.
RECIPE_HASH=$(cat "$HERE/build-python.sh" "$HERE/Setup.local" \
    "$HERE/stdlib-files.txt" "$HERE/shrink_python.py" \
    | sha256sum | cut -d' ' -f1)
RECIPE_HASH="$RECIPE_HASH $($MUSL_CC --version | head -1)"
if [ -f "$STAMP" ] && [ -f "$OUT_BIN" ] && [ -f "$OUT_ZIP" ] && \
   [ -f "$OUT_LANDMARK" ] && \
   [ "$(cat "$STAMP")" = "$RECIPE_HASH" ]; then
    echo "python: cached build (recipe unchanged)"
    exit 0
fi

if [ ! -f "$SRC/configure" ]; then
    tar -xzf "$TARBALL" -C "$CACHE"
fi
cd "$SRC"
cp "$HERE/Setup.local" Modules/Setup.local

# Cross-configure for musl: native configure trips on the
# host multiarch triplet (musl-gcc --print-multiarch reports
# the gnu triplet). PKG_CONFIG=/bin/false keeps glibc
# zlib/libffi/OpenSSL from leaking into the musl build
# (binascii would otherwise demand zlib.h). Cache vars are
# the documented CPython cross-compile answers: musl
# getaddrinfo works, /dev/ptmx exists on Tushi (M14 /dev),
# /dev/ptc does not. --prefix=/usr so the compiled-in
# sys.path finds /usr/lib/python312.zip with no env vars.
# -Oz + gc-sections + no docstrings + no unwind tables
# (eh_frame alone is ~340 KB; CPython needs no C++ unwind):
# TushiFS max file size is 4,243,456 B and the interpreter
# must fit. Reconfigure when the flag recipe changes.
PY_CFLAGS="-Oz -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -fmerge-all-constants -fno-ident"
PY_LDFLAGS="-static -Wl,--gc-sections -Wl,--build-id=none -Wl,-z,max-page-size=4096"
# No LTO: measured bigger (+64 KB) and far slower here.
PY_CONFIGURE_EXTRA=""
if [ ! -f Makefile ] || \
   [ "$(cat "$CACHE/.configure-recipe" 2>/dev/null)" != "$PY_CFLAGS|$PY_LDFLAGS|$PY_CONFIGURE_EXTRA|$MUSL_CC" ]; then
    make distclean >/dev/null 2>&1 || true
    cp "$HERE/Setup.local" Modules/Setup.local
    CC="$MUSL_CC" \
    CFLAGS="$PY_CFLAGS" \
    LDFLAGS="$PY_LDFLAGS" \
    PKG_CONFIG=/bin/false \
    ac_cv_buggy_getaddrinfo=no \
    ac_cv_file__dev_ptmx=yes \
    ac_cv_file__dev_ptc=no \
    ./configure \
        --build=x86_64-linux-gnu \
        --host=x86_64-linux-musl \
        --with-build-python="$BUILD_PYTHON" \
        --prefix=/usr \
        --disable-shared \
        --without-ensurepip \
        --disable-test-modules \
        --without-doc-strings \
        --without-readline \
        $PY_CONFIGURE_EXTRA \
        > "$CACHE/configure.log" 2>&1 || {
        echo "ERROR: CPython configure failed; tail of" >&2
        echo "$CACHE/configure.log:" >&2
        tail -20 "$CACHE/configure.log" >&2
        exit 1
    }
    # configure creates its own Setup.local; ours wins.
    cp "$HERE/Setup.local" Modules/Setup.local
    echo "$PY_CFLAGS|$PY_LDFLAGS|$PY_CONFIGURE_EXTRA|$MUSL_CC" > "$CACHE/.configure-recipe"
fi
cp "$HERE/Setup.local" Modules/Setup.local

make -j"$JOBS" python > "$CACHE/make.log" 2>&1 || {
    echo "ERROR: CPython make failed; tail of $CACHE/make.log:" >&2
    tail -30 "$CACHE/make.log" >&2
    exit 1
}

# Strip into place (the unstripped binary is far over the
# TushiFS file-size limit; stripped size is reported and
# asserted by the Makefile verify step).
strip -o "$OUT_BIN.tmp" python
# Remove the whole pages of the never-read `initial`
# runtime-state copy (see shrink_python.py for the proof
# obligation and the declared re-initialization cost):
# without this the binary is ~4.58 MB, over the TushiFS
# 4,243,456 B max file size; with it ~4.13 MB.
"$BUILD_PYTHON" "$HERE/shrink_python.py" python "$OUT_BIN.tmp"
mv "$OUT_BIN.tmp" "$OUT_BIN"
chmod 755 "$OUT_BIN"

# Stdlib subset zip: stored entries (interpreter has no
# zlib), fixed timestamps for reproducibility, exactly the
# committed file list, shipped as hash-based .pyc (no
# source compile at import: compiling ~1.3 MB of stdlib
# source in QEMU TCG blew the boot-test timeout; the
# frozen/landmark os.py stays source). A listed file
# missing from the tarball is a loud failure.
"$BUILD_PYTHON" - "$SRC/Lib" "$HERE/stdlib-files.txt" "$OUT_ZIP" <<'PYEOF'
import os, py_compile, sys, tempfile, zipfile
lib, listfile, out = sys.argv[1], sys.argv[2], sys.argv[3]
names = [l.strip() for l in open(listfile)
         if l.strip() and not l.startswith("#")]
with zipfile.ZipFile(out + ".tmp", "w", zipfile.ZIP_STORED) as z:
    for name in names:
        path = os.path.join(lib, name)
        if not os.path.isfile(path):
            sys.exit(f"python: stdlib file missing in tarball: {name}")
        assert name.endswith(".py")
        with tempfile.NamedTemporaryFile(suffix=".pyc") as tmp:
            py_compile.compile(
                path, cfile=tmp.name, dfile=name, doraise=True,
                invalidation_mode=py_compile.PycInvalidationMode.CHECKED_HASH)
            data = open(tmp.name, "rb").read()
        info = zipfile.ZipInfo(name[:-3] + ".pyc",
                               date_time=(2026, 1, 1, 0, 0, 0))
        info.external_attr = 0o644 << 16
        z.writestr(info, data)
os.replace(out + ".tmp", out)
print(f"python: stdlib zip {len(names)} files, "
      f"{os.path.getsize(out)} bytes")
PYEOF

cp "$SRC/Lib/os.py" "$OUT_LANDMARK"
echo "$RECIPE_HASH" > "$STAMP"
echo "python: built $OUT_BIN ($(stat -c%s "$OUT_BIN") bytes)" \
     "+ $OUT_ZIP ($(stat -c%s "$OUT_ZIP") bytes)"
