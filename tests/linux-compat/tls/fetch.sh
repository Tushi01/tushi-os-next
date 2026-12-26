#!/bin/sh
# Fetch pinned Mbed TLS sources into a build directory and
# verify against the pinned checksum. Sources are NOT committed
# (build/ is gitignored); this script is the reproducible recipe.
#
#   Mbed TLS 3.6.2 (dual Apache-2.0 OR GPL-2.0-or-later; this
#   project takes it under Apache-2.0, see docs/THIRD-PARTY.md)
#     https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.2/mbedtls-3.6.2.tar.bz2
#     sha256 pinned here from the official GitHub release asset.
#
# Usage: fetch.sh <dest-dir>
# Idempotent: a cached archive with a matching checksum is
# reused without network. A checksum mismatch is a hard
# failure, never a silent fallback.
set -eu

DEST=${1:?usage: fetch.sh <dest-dir>}
mkdir -p "$DEST"
DEST=$(cd "$DEST" && pwd)

VER=3.6.2
TARBALL=mbedtls-$VER.tar.bz2
URL=https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-$VER/$TARBALL
SHA256=8b54fb9bcf4d5a7078028e0520acddefb7900b3e66fec7f7175bb5b7d85ccdca

if [ -f "$DEST/$TARBALL" ] && \
   echo "$SHA256  $DEST/$TARBALL" | sha256sum -c - >/dev/null 2>&1; then
    echo "tls-fetch: cached $TARBALL (sha256 ok)"
else
    echo "tls-fetch: downloading $URL"
    curl -fL --retry 3 -o "$DEST/$TARBALL.tmp" "$URL"
    echo "$SHA256  $DEST/$TARBALL.tmp" | sha256sum -c -
    mv "$DEST/$TARBALL.tmp" "$DEST/$TARBALL"
fi

if [ ! -f "$DEST/mbedtls-$VER/include/mbedtls/ssl.h" ]; then
    tar -xjf "$DEST/$TARBALL" -C "$DEST"
fi
echo "tls-fetch: Mbed TLS $VER ready in $DEST"
