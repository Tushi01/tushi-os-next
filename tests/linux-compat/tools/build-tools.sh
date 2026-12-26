#!/bin/sh
# Build real upstream CLI tools (pinned releases) as static musl
# binaries for Tushi OS NEXT. No third-party source or binary is
# committed: official tarballs are fetched into the build cache,
# verified against the pinned SHA-256 below, extracted there and
# built with musl-gcc -static. Licences: GNU make/tar/gzip are
# GPL-3.0-or-later, curl is MIT/X-derivate (curl licence); see
# docs/THIRD-PARTY.md.
#
#   GNU make 4.4.1  https://ftp.gnu.org/gnu/make/make-4.4.1.tar.gz
#   GNU tar  1.35   https://ftp.gnu.org/gnu/tar/tar-1.35.tar.xz
#   GNU gzip 1.13   https://ftp.gnu.org/gnu/gzip/gzip-1.13.tar.xz
#   curl     8.11.1 https://curl.se/download/curl-8.11.1.tar.xz
# SHA-256 pinned from the official HTTPS downloads above and
# verified on every build (cached or fresh); a mismatch or a
# blocked download fails the build loudly, never a skip.
#
# curl is built WITH TLS: --with-mbedtls against the pinned
# Mbed TLS 3.6.2 static libs (same version as the M17
# musl-tls client, fetched/built by the Makefile into
# build/tls-src; MBEDTLS_DIR must point there). Default trust
# is the Mozilla CA bundle pinned below, compiled in as
# --with-ca-bundle=/etc/ssl/certs/ca-certificates.crt and
# shipped in the image at that path. Still without
# zlib/brotli/zstd/libpsl/libidn2/nghttp2 (HTTP/1.1 only).
# Guest proofs: loopback HTTP (tools-test.sh, M6) and
# verified HTTPS vs the local TLS peer harness
# (curl-https-test.sh in the M17 boot scenario). Real
# internet egress is NOT TESTED.
#
#   CA bundle cacert-2026-12-03.pem (Mozilla roots via
#   curl.se caextract, 113 certs)
#   https://curl.se/ca/cacert-2026-12-03.pem
#   SHA-256 pinned from the official .sha256 sidecar and
#   verified on every build like the tarballs.
#
# Usage: build-tools.sh <output-dir> <cache-dir>
# Env:   MUSL_CC        musl compiler (default musl-gcc)
#        TOOLS_TARBALL_DIR  directory with pre-fetched tarballs
#                       to copy from instead of downloading
#                       (still checksum-verified; offline/CI)
#        MBEDTLS_DIR    built Mbed TLS 3.6.2 tree (include/ +
#                       library/*.a, musl static); required
set -eu

MAKE_VER=4.4.1
MAKE_SHA256=dd16fb1d67bfab79a72f5e8390735c49e3e8e70b4945a15ab1f81ddb78658fb3
TAR_VER=1.35
TAR_SHA256=4d62ff37342ec7aed748535323930c7cf94acf71c3591882b26a7ea50f3edc16
GZIP_VER=1.13
GZIP_SHA256=7454eb6935db17c6655576c2e1b0fabefd38b4d0936e0f87f48cd062ce91a057
CURL_VER=8.11.1
CURL_SHA256=c7ca7db48b0909743eaef34250da02c19bc61d4f1dcedd6603f109409536ab56
MBEDTLS_VER=3.6.2
CACERT_FILE=cacert-2026-12-03.pem
CACERT_SHA256=e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12

OUT=$1
CACHE=$2
MUSL_CC=${MUSL_CC:-musl-gcc}
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

command -v "$MUSL_CC" >/dev/null 2>&1 || {
    echo "ERROR: $MUSL_CC not found. Tools need the musl" >&2
    echo "toolchain: sudo apt-get install -y musl-tools" >&2
    exit 1
}
mkdir -p "$CACHE" "$OUT"
OUT=$(cd "$OUT" && pwd)
CACHE=$(cd "$CACHE" && pwd)

# curl links the M17-pinned Mbed TLS: refuse anything else, so
# the TLS version claim can never drift from musl-tls.
if [ -z "${MBEDTLS_DIR:-}" ] ||    [ ! -f "$MBEDTLS_DIR/include/mbedtls/ssl.h" ] ||    [ ! -f "$MBEDTLS_DIR/library/libmbedtls.a" ]; then
    echo "ERROR: MBEDTLS_DIR must point at the built Mbed TLS" >&2
    echo "$MBEDTLS_VER tree (Makefile: build/tls-src/mbedtls-$MBEDTLS_VER," >&2
    echo "target build/compat/musl-tls builds the libs)." >&2
    exit 1
fi
MBEDTLS_DIR=$(cd "$MBEDTLS_DIR" && pwd)
if ! grep -q "\"$MBEDTLS_VER\""         "$MBEDTLS_DIR/include/mbedtls/build_info.h"; then
    echo "ERROR: $MBEDTLS_DIR is not Mbed TLS $MBEDTLS_VER" >&2
    exit 1
fi
# curl's configure expects a prefix with include/ + lib/;
# the Mbed TLS build tree has library/*.a. Stage symlinks.
MBEDTLS_PREFIX=$CACHE/mbedtls-prefix
rm -rf "$MBEDTLS_PREFIX"
mkdir -p "$MBEDTLS_PREFIX/lib"
ln -s "$MBEDTLS_DIR/include" "$MBEDTLS_PREFIX/include"
for lib in libmbedtls.a libmbedx509.a libmbedcrypto.a; do
    ln -s "$MBEDTLS_DIR/library/$lib" "$MBEDTLS_PREFIX/lib/$lib"
done

# Rebuild when this script (versions/flags) changed, so an edit
# can never silently ship stale binaries.
STAMP=$CACHE/.tools-stamp
SCRIPT_SUM=$(sha256sum "$HERE/build-tools.sh" | cut -d' ' -f1)
if [ -f "$STAMP" ] && [ "$(cat "$STAMP")" = "$SCRIPT_SUM" ] && \
   [ -x "$OUT/make" ] && [ -x "$OUT/tar" ] && \
   [ -x "$OUT/gzip" ] && [ -x "$OUT/curl" ] && \
   [ -f "$OUT/ca-certificates.crt" ]; then
    echo "tools: cached (make $MAKE_VER, tar $TAR_VER," \
         "gzip $GZIP_VER, curl $CURL_VER+mbedTLS $MBEDTLS_VER" \
         "static musl)"
    exit 0
fi

fetch() { # url file sha256
    if [ -n "${TOOLS_TARBALL_DIR:-}" ] && \
       [ -f "$TOOLS_TARBALL_DIR/$2" ]; then
        cp "$TOOLS_TARBALL_DIR/$2" "$CACHE/$2"
    elif [ ! -f "$CACHE/$2" ]; then
        echo "tools: fetching $1"
        if command -v curl >/dev/null 2>&1; then
            curl -fsSL --retry 3 -o "$CACHE/$2.tmp" "$1"
        elif command -v wget >/dev/null 2>&1; then
            wget -q -O "$CACHE/$2.tmp" "$1"
        else
            echo "ERROR: need curl or wget to fetch $2, or set" >&2
            echo "TOOLS_TARBALL_DIR=/path/to/tarballs" >&2
            exit 1
        fi
        mv "$CACHE/$2.tmp" "$CACHE/$2"
    fi
    echo "$3  $CACHE/$2" | sha256sum -c - >/dev/null || {
        echo "ERROR: $CACHE/$2 sha256 mismatch (expected $3);" >&2
        echo "refusing to build unverified source." >&2
        exit 1
    }
}

# build_one <name> <srcdir> <binary-in-src> <extra-ldflags>
#           <configure-args...>
build_one() {
    name=$1; src=$2; bin=$3; xld=$4; shift 4
    # Per-tool stamp: an interrupted build resumes where it
    # stopped instead of reconfiguring everything.
    if [ -x "$OUT/$name" ] && [ -f "$CACHE/.$name-stamp" ] && \
       [ "$(cat "$CACHE/.$name-stamp")" = "$SCRIPT_SUM" ]; then
        echo "tools: $name cached"
        return
    fi
    echo "tools: building $name (static musl)"
    rm -rf "$CACHE/$src"
    tar -xf "$CACHE/$src.tar."* -C "$CACHE"
    # FORCE_UNSAFE_CONFIGURE: GNU tar's configure refuses to
    # run as root (CI containers); the check guards its own
    # mknod probe, irrelevant to this static build.
    if ! ( cd "$CACHE/$src" && \
           FORCE_UNSAFE_CONFIGURE=1 CC="$MUSL_CC" CFLAGS=-O2 \
           LDFLAGS="-static -s" ./configure "$@" \
               >"$CACHE/$name-configure.log" 2>&1 && \
           make -j"$(nproc 2>/dev/null || echo 2)" \
               LDFLAGS="-static -s $xld" \
               >"$CACHE/$name-make.log" 2>&1 ); then
        echo "ERROR: $name build failed; last log lines:" >&2
        tail -n 20 "$CACHE/$name-configure.log" >&2 || true
        tail -n 20 "$CACHE/$name-make.log" >&2 || true
        exit 1
    fi
    cp "$CACHE/$src/$bin" "$OUT/$name"
    chmod +x "$OUT/$name"
    # Static proof: no PT_INTERP in the shipped binary.
    if readelf -l "$OUT/$name" 2>/dev/null | grep -q INTERP; then
        echo "ERROR: $OUT/$name is not static (PT_INTERP)" >&2
        exit 1
    fi
    echo "$SCRIPT_SUM" > "$CACHE/.$name-stamp"
    echo "tools: $name -> $OUT/$name ($(wc -c <"$OUT/$name") bytes)"
}

fetch "https://ftp.gnu.org/gnu/make/make-$MAKE_VER.tar.gz" \
    "make-$MAKE_VER.tar.gz" "$MAKE_SHA256"
fetch "https://ftp.gnu.org/gnu/tar/tar-$TAR_VER.tar.xz" \
    "tar-$TAR_VER.tar.xz" "$TAR_SHA256"
fetch "https://ftp.gnu.org/gnu/gzip/gzip-$GZIP_VER.tar.xz" \
    "gzip-$GZIP_VER.tar.xz" "$GZIP_SHA256"
fetch "https://curl.se/download/curl-$CURL_VER.tar.xz" \
    "curl-$CURL_VER.tar.xz" "$CURL_SHA256"
fetch "https://curl.se/ca/$CACERT_FILE" \
    "$CACERT_FILE" "$CACERT_SHA256"
cp "$CACHE/$CACERT_FILE" "$OUT/ca-certificates.crt"

build_one make "make-$MAKE_VER" make "" \
    --disable-nls --without-guile --disable-load
build_one tar "tar-$TAR_VER" src/tar "" --disable-nls
build_one gzip "gzip-$GZIP_VER" gzip "" --disable-nls
# curl links via libtool, which drops plain -static:
# -all-static is the libtool spelling that survives. It is
# passed at make time only (gcc rejects it in configure
# compiler tests). The make-time LDFLAGS override also
# clobbers configure's -L for the mbedTLS prefix, so repeat
# it here or the final link cannot find -lmbedtls.
build_one curl "curl-$CURL_VER" src/curl \
    "-all-static -L$MBEDTLS_PREFIX/lib" \
    --disable-shared --enable-static \
    --with-mbedtls="$MBEDTLS_PREFIX" \
    --with-ca-bundle=/etc/ssl/certs/ca-certificates.crt \
    --without-ca-path \
    --without-libpsl --without-libidn2 --without-nghttp2 \
    --without-zlib --without-brotli --without-zstd \
    --without-libssh2 \
    --disable-ipv6 --disable-ldap --disable-ldaps \
    --disable-rtsp --disable-dict --disable-telnet \
    --disable-tftp --disable-pop3 --disable-imap \
    --disable-smb --disable-smtp --disable-gopher \
    --disable-mqtt --disable-ftp --disable-file \
    --disable-manual --disable-docs

# Host-side build proof (the guest claim is the boot tests):
# the static musl binary also runs on the host, so assert the
# TLS backend really linked instead of trusting configure.
ver=$("$OUT/curl" --version) || {
    echo "ERROR: built curl does not run on host" >&2; exit 1; }
case "$ver" in
    *"mbedTLS/$MBEDTLS_VER"*"Protocols: http https"*) ;;
    *) echo "ERROR: curl built without mbedTLS/https:" >&2
       echo "$ver" >&2; exit 1 ;;
esac

echo "$SCRIPT_SUM" > "$STAMP"
echo "tools: make $MAKE_VER + tar $TAR_VER + gzip $GZIP_VER" \
     "+ curl $CURL_VER (mbedTLS $MBEDTLS_VER, Mozilla CA" \
     "bundle $CACERT_FILE) static musl ready"
