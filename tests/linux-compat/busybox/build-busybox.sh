#!/bin/sh
# Build real BusyBox (pinned upstream release) as a static musl
# binary for Tushi OS NEXT. No BusyBox source or binary is
# committed to this repository: the official tarball is fetched
# into the build cache, verified against the pinned SHA-256
# below (matches https://busybox.net/downloads/busybox-1.37.0.tar.bz2.sha256),
# extracted there, configured from busybox.config.fragment and
# built with musl-gcc. BusyBox is GPL-2.0-only; see
# docs/THIRD-PARTY.md.
#
# Usage: build-busybox.sh <output-binary> <cache-dir>
# Env:   MUSL_CC        musl compiler (default musl-gcc)
#        BUSYBOX_TARBALL  pre-fetched tarball to use instead of
#                       downloading (still checksum-verified;
#                       for offline/CI caches)
#        BUSYBOX_URL    download URL override (checksum still
#                       pinned, so a mirror cannot change bytes)
set -eu

BUSYBOX_VERSION=1.37.0
BUSYBOX_SHA256=3311dff32e746499f4df0d5df04d7eb396382d7e108bb9250e7b519b837043a4
BUSYBOX_URL=${BUSYBOX_URL:-https://busybox.net/downloads/busybox-${BUSYBOX_VERSION}.tar.bz2}
MUSL_CC=${MUSL_CC:-musl-gcc}

OUT=$1
CACHE=$2
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FRAGMENT=$HERE/busybox.config.fragment
SRC=$CACHE/busybox-$BUSYBOX_VERSION
TARBALL=$CACHE/busybox-$BUSYBOX_VERSION.tar.bz2

command -v "$MUSL_CC" >/dev/null 2>&1 || {
    echo "ERROR: $MUSL_CC not found. BusyBox needs the musl" >&2
    echo "toolchain: sudo apt-get install -y musl-tools" >&2
    exit 1
}
mkdir -p "$CACHE" "$(dirname -- "$OUT")"

if [ -n "${BUSYBOX_TARBALL:-}" ]; then
    cp "$BUSYBOX_TARBALL" "$TARBALL"
elif [ ! -f "$TARBALL" ]; then
    echo "busybox: fetching $BUSYBOX_URL"
    if command -v curl >/dev/null 2>&1; then
        curl -fsSL --retry 3 -o "$TARBALL.tmp" "$BUSYBOX_URL"
    elif command -v wget >/dev/null 2>&1; then
        wget -q -O "$TARBALL.tmp" "$BUSYBOX_URL"
    else
        echo "ERROR: need curl or wget to fetch BusyBox, or set" >&2
        echo "BUSYBOX_TARBALL=/path/to/busybox-$BUSYBOX_VERSION.tar.bz2" >&2
        exit 1
    fi
    mv "$TARBALL.tmp" "$TARBALL"
fi

# Pinned checksum, verified on every build (cached or fresh).
echo "$BUSYBOX_SHA256  $TARBALL" | sha256sum -c - >/dev/null || {
    echo "ERROR: $TARBALL sha256 mismatch (expected" >&2
    echo "$BUSYBOX_SHA256); refusing to build unverified source." >&2
    exit 1
}

# Re-extract when the fragment changed since the last build, so a
# config edit can never silently ship a stale binary.
STAMP=$CACHE/.busybox-config-stamp
FRAG_SUM=$(sha256sum "$FRAGMENT" | cut -d' ' -f1)
if [ ! -x "$SRC/busybox" ] || [ ! -f "$STAMP" ] || \
   [ "$(cat "$STAMP")" != "$FRAG_SUM" ]; then
    rm -rf "$SRC"
    tar -xjf "$TARBALL" -C "$CACHE"
    ( cd "$SRC"
      make allnoconfig >/dev/null
      while IFS='=' read -r key val; do
          case "$key" in ''|'#'*) continue ;; esac
          if grep -q "^# $key is not set" .config; then
              sed -i "s|^# $key is not set|$key=$val|" .config
          elif grep -q "^$key=" .config; then
              sed -i "s|^$key=.*|$key=$val|" .config
          else
              echo "ERROR: $key not a BusyBox $BUSYBOX_VERSION" >&2
              echo "config symbol (fragment out of date)" >&2
              exit 1
          fi
      done < "$FRAGMENT"
      yes '' | make oldconfig >/dev/null
      # The fragment must survive oldconfig: a symbol dropped by
      # unmet dependencies is a loud failure, never a smaller
      # applet set than the test script expects.
      while IFS='=' read -r key val; do
          case "$key" in ''|'#'*) continue ;; esac
          grep -q "^$key=$val\$" .config || {
              echo "ERROR: $key=$val did not survive oldconfig" >&2
              exit 1
          }
      done < "$FRAGMENT"
      make -j"$(nproc 2>/dev/null || echo 2)" \
          CC="$MUSL_CC" HOSTCC="${HOSTCC:-gcc}" >/dev/null
    )
    echo "$FRAG_SUM" > "$STAMP"
fi

cp "$SRC/busybox" "$OUT"
chmod +x "$OUT"
echo "busybox: $BUSYBOX_VERSION static musl -> $OUT"
