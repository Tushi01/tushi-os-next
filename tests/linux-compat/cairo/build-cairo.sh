#!/bin/sh
# Build the real upstream graphics/font stack (pinned
# releases) as static musl libraries + the named test app
# /bin/cairo-test for Tushi OS NEXT (SWARM3 track C,
# GTK-prep: the stack GTK would sit on, image surface only,
# no GTK claim). No third-party source, binary or font is
# committed: official tarballs are fetched into the build
# cache, verified against the pinned SHA-256 below,
# extracted there and built with musl-gcc -static.
# Licences: cairo LGPL-2.1-or-later OR MPL-1.1 (taken under
# LGPL-2.1), pixman MIT, fontconfig MIT-like (HPND),
# freetype FTL OR GPL-2.0-or-later (taken under FTL), expat
# MIT, libpng PNG Reference Library License v2, zlib zlib
# licence, DejaVu fonts permissive licence; see
# docs/THIRD-PARTY.md.
#
#   zlib       1.3.1   https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
#                      (fallback: https://zlib.net/fossils/zlib-1.3.1.tar.gz,
#                      same pinned SHA-256; the fossils copy
#                      returned wrong content in CI, correctly
#                      rejected by the checksum)
#   libpng     1.6.43  https://download.sourceforge.net/libpng/libpng-1.6.43.tar.xz
#   expat      2.6.4   https://github.com/libexpat/libexpat/releases/download/R_2_6_4/expat-2.6.4.tar.xz
#   freetype   2.13.3  https://download.savannah.gnu.org/releases/freetype/freetype-2.13.3.tar.xz
#   pixman     0.42.2  https://www.cairographics.org/releases/pixman-0.42.2.tar.gz
#   fontconfig 2.15.0  https://www.freedesktop.org/software/fontconfig/release/fontconfig-2.15.0.tar.xz
#   cairo      1.16.0  https://www.cairographics.org/releases/cairo-1.16.0.tar.xz
#   DejaVu     2.37    https://github.com/dejavu-fonts/dejavu-fonts/releases/download/version_2_37/dejavu-fonts-ttf-2.37.zip
# SHA-256 pinned from the official HTTPS downloads above and
# verified on every build (cached or fresh); a mismatch or a
# blocked download fails the build loudly, never a skip.
# Versions are the newest releases whose upstream tarballs
# still ship an autotools configure (cairo/pixman/fontconfig
# newer releases are meson-only; meson/ninja are not in the
# CI toolchain). That is a declared pinning reason, not a
# claim that these are the latest upstream releases.
#
# Build-time host tools: musl-gcc, pkg-config, gperf
# (fontconfig generates fcobjshash.h with it; the tarball
# does not ship the generated header), unzip (DejaVu zip),
# curl or wget. Missing tool = loud failure with the apt
# line, never a silent skip. CI installs them explicitly.
#
# Feature surface, declared: cairo image+PNG+FreeType+
# fontconfig backends only (no Xlib/XCB/GL/PDF/PS/SVG/script/
# gobject), freetype without harfbuzz/brotli/bzip2,
# fontconfig with expat (no libxml2), docs/cache-build off.
# pkg-config is restricted to the build prefix
# (PKG_CONFIG_LIBDIR) so no host glibc library can leak into
# the static musl link.
#
# Usage: build-cairo.sh <out-bin> <out-font> <cache-dir>
# Env:   MUSL_CC          musl compiler (default musl-gcc)
#        CAIRO_TARBALL_DIR directory with pre-fetched
#                       tarballs to copy from instead of
#                       downloading (still checksum-verified;
#                       offline/CI caches)
set -eu

ZLIB_VER=1.3.1
ZLIB_SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23
PNG_VER=1.6.43
PNG_SHA256=6a5ca0652392a2d7c9db2ae5b40210843c0bbc081cbd410825ab00cc59f14a6c
EXPAT_VER=2.6.4
EXPAT_SHA256=a695629dae047055b37d50a0ff4776d1d45d0a4c842cf4ccee158441f55ff7ee
FT_VER=2.13.3
FT_SHA256=0550350666d427c74daeb85d5ac7bb353acba5f76956395995311a9c6f063289
PIXMAN_VER=0.42.2
PIXMAN_SHA256=ea1480efada2fd948bc75366f7c349e1c96d3297d09a3fe62626e38e234a625e
FC_VER=2.15.0
FC_SHA256=63a0658d0e06e0fa886106452b58ef04f21f58202ea02a94c39de0d3335d7c0e
CAIRO_VER=1.16.0
CAIRO_SHA256=5e7b29b3f113ef870d1e3ecf8adf21f923396401604bda16d44be45e66052331
DEJAVU_VER=2.37
DEJAVU_SHA256=7576310b219e04159d35ff61dd4a4ec4cdba4f35c00e002a136f00e96a908b0a
# DejaVuSans.ttf inside the pinned zip, verified after
# extraction so the shipped font bytes are pinned too.
DEJAVU_FONT_SHA256=7da195a74c55bef988d0d48f9508bd5d849425c1770dba5d7bfc6ce9ed848954

OUT_BIN=$1
OUT_FONT=$2
CACHE=$3
MUSL_CC=${MUSL_CC:-musl-gcc}
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

for tool in "$MUSL_CC" pkg-config gperf unzip tar sha256sum; do
    command -v "$tool" >/dev/null 2>&1 || {
        echo "ERROR: $tool not found. Cairo stack build needs:" >&2
        echo "  sudo apt-get install -y musl-tools pkg-config" \
             "gperf unzip" >&2
        exit 1
    }
done
mkdir -p "$CACHE" "$(dirname -- "$OUT_BIN")" \
    "$(dirname -- "$OUT_FONT")"
CACHE=$(cd "$CACHE" && pwd)
OUT_BIN=$(cd "$(dirname -- "$OUT_BIN")" && pwd)/$(basename -- "$OUT_BIN")
OUT_FONT=$(cd "$(dirname -- "$OUT_FONT")" && pwd)/$(basename -- "$OUT_FONT")
PREFIX=$CACHE/prefix
SRC=$CACHE/src
mkdir -p "$PREFIX" "$SRC"

# Rebuild libraries from scratch when the library part of
# this script (versions/flags, everything above the app
# link) changed, so an edit can never silently ship stale
# libraries; downloads stay cached (checksum-verified).
# The app itself is relinked whenever cairo_test.c or this
# script is newer than the binary (cheap), without forcing
# a library rebuild for a test-only edit.
LIB_SUM=$(sed -n '1,/^# Named test app/p' \
    "$HERE/build-cairo.sh" | sha256sum | cut -d' ' -f1)
STAMP=$CACHE/.cairo-lib-stamp
if [ -f "$STAMP" ] && [ "$(cat "$STAMP")" = "$LIB_SUM" ] && \
   [ -x "$OUT_BIN" ] && [ -f "$OUT_FONT" ] && \
   [ ! "$HERE/cairo_test.c" -nt "$OUT_BIN" ] && \
   [ ! "$HERE/build-cairo.sh" -nt "$OUT_BIN" ]; then
    echo "cairo: cached (cairo $CAIRO_VER pixman $PIXMAN_VER" \
         "fontconfig $FC_VER freetype $FT_VER static musl)"
    exit 0
fi
if [ ! -f "$STAMP" ] || [ "$(cat "$STAMP")" != "$LIB_SUM" ]; then
    rm -rf "$PREFIX" "$SRC" "$CACHE"/.done-*
    mkdir -p "$PREFIX" "$SRC"
fi

fetch() { # url file sha256 [fallback-url]
    primary=$1; file=$2; sha=$3; fallback=${4:-}
    if [ -n "${CAIRO_TARBALL_DIR:-}" ] && \
       [ -f "$CAIRO_TARBALL_DIR/$file" ]; then
        cp "$CAIRO_TARBALL_DIR/$file" "$CACHE/$file"
    elif [ -f "$CACHE/$file" ] && \
         echo "$sha  $CACHE/$file" | sha256sum -c - \
             >/dev/null 2>&1; then
        : # cached copy already matches the pinned checksum
    else
        if [ -f "$CACHE/$file" ]; then
            echo "cairo: cached $file sha256 mismatch;" \
                 "refetching" >&2
            rm -f "$CACHE/$file"
        fi
        if ! command -v curl >/dev/null 2>&1 && \
           ! command -v wget >/dev/null 2>&1; then
            echo "ERROR: need curl or wget to fetch $file, or set" >&2
            echo "CAIRO_TARBALL_DIR=/path/to/tarballs" >&2
            exit 1
        fi
        # Try the primary, then the fallback if given. A
        # download error or a sha256 mismatch (wrong content
        # served with HTTP 200) moves on to the next URL;
        # only a checksum-verified tarball is ever accepted.
        for url in "$primary" "$fallback"; do
            [ -n "$url" ] || continue
            echo "cairo: fetching $url"
            rm -f "$CACHE/$file.tmp"
            if command -v curl >/dev/null 2>&1; then
                curl -fsSL --retry 3 -o "$CACHE/$file.tmp" \
                    "$url" || {
                    echo "cairo: fetch failed: $url" >&2
                    rm -f "$CACHE/$file.tmp"
                    continue
                }
            else
                wget -q --tries=3 -O "$CACHE/$file.tmp" \
                    "$url" || {
                    echo "cairo: fetch failed: $url" >&2
                    rm -f "$CACHE/$file.tmp"
                    continue
                }
            fi
            if echo "$sha  $CACHE/$file.tmp" | \
               sha256sum -c - >/dev/null 2>&1; then
                mv "$CACHE/$file.tmp" "$CACHE/$file"
                break
            fi
            echo "cairo: sha256 mismatch from $url" \
                 "(expected $sha); refusing it" >&2
            rm -f "$CACHE/$file.tmp"
        done
        if [ ! -f "$CACHE/$file" ]; then
            echo "ERROR: could not fetch a sha256-verified" \
                 "$file (expected $sha);" >&2
            echo "refusing to build unverified source." >&2
            exit 1
        fi
    fi
    echo "$sha  $CACHE/$file" | sha256sum -c - >/dev/null || {
        echo "ERROR: $CACHE/$file sha256 mismatch (expected $sha);" >&2
        echo "refusing to build unverified source." >&2
        exit 1
    }
}

fetch "https://github.com/madler/zlib/releases/download/v$ZLIB_VER/zlib-$ZLIB_VER.tar.gz" \
    "zlib-$ZLIB_VER.tar.gz" "$ZLIB_SHA256" \
    "https://zlib.net/fossils/zlib-$ZLIB_VER.tar.gz"
fetch "https://download.sourceforge.net/libpng/libpng-$PNG_VER.tar.xz" \
    "libpng-$PNG_VER.tar.xz" "$PNG_SHA256"
fetch "https://github.com/libexpat/libexpat/releases/download/R_2_6_4/expat-$EXPAT_VER.tar.xz" \
    "expat-$EXPAT_VER.tar.xz" "$EXPAT_SHA256"
fetch "https://download.savannah.gnu.org/releases/freetype/freetype-$FT_VER.tar.xz" \
    "freetype-$FT_VER.tar.xz" "$FT_SHA256"
fetch "https://www.cairographics.org/releases/pixman-$PIXMAN_VER.tar.gz" \
    "pixman-$PIXMAN_VER.tar.gz" "$PIXMAN_SHA256"
fetch "https://www.freedesktop.org/software/fontconfig/release/fontconfig-$FC_VER.tar.xz" \
    "fontconfig-$FC_VER.tar.xz" "$FC_SHA256"
fetch "https://www.cairographics.org/releases/cairo-$CAIRO_VER.tar.xz" \
    "cairo-$CAIRO_VER.tar.xz" "$CAIRO_SHA256"
fetch "https://github.com/dejavu-fonts/dejavu-fonts/releases/download/version_2_37/dejavu-fonts-ttf-$DEJAVU_VER.zip" \
    "dejavu-fonts-ttf-$DEJAVU_VER.zip" "$DEJAVU_SHA256"

export CC=$MUSL_CC
export CFLAGS="-O2"
export CPPFLAGS="-I$PREFIX/include"
export LDFLAGS="-L$PREFIX/lib"
export PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig:$PREFIX/share/pkgconfig"
# Only our prefix: a host .pc file must never satisfy a
# dependency of the static musl build.
export PKG_CONFIG_LIBDIR="$PREFIX/lib/pkgconfig:$PREFIX/share/pkgconfig"
JOBS=$(nproc 2>/dev/null || echo 2)

# build_lib <name> <archive> <srcdir> <configure-args...>
build_lib() {
    name=$1; archive=$2; srcdir=$3; shift 3
    if [ -f "$CACHE/.done-$name" ]; then
        echo "cairo: $name cached"
        return
    fi
    echo "cairo: building $name (static musl)"
    rm -rf "$SRC/$srcdir"
    tar -xf "$CACHE/$archive" -C "$SRC"
    # Install ONLY into the staging prefix: sysconfdir and
    # localstatedir are pinned under $PREFIX for every lib,
    # never the host /etc or /var. (fontconfig used to pass
    # --sysconfdir=/etc --localstatedir=/var, so `make
    # install` wrote the build host's /etc/fonts -- masked
    # when building as root, fatal in CI as a normal user:
    # "cannot remove '/etc/fonts/conf.d/README': Permission
    # denied".) Guest runtime paths do not come from these
    # dirs: the image ships our fonts.conf as
    # /etc/fonts/fonts.conf (Makefile) and cairo-test points
    # FONTCONFIG_FILE at it before FcInit, so the staging
    # copies fontconfig installs under $PREFIX/etc are never
    # read in the guest.
    if ! ( cd "$SRC/$srcdir" && \
           ./configure --prefix="$PREFIX" \
               --sysconfdir="$PREFIX/etc" \
               --localstatedir="$PREFIX/var" "$@" \
               >"$CACHE/$name-configure.log" 2>&1 && \
           make -j"$JOBS" >"$CACHE/$name-make.log" 2>&1 && \
           make install >"$CACHE/$name-install.log" 2>&1 ); then
        echo "ERROR: $name build failed; last log lines:" >&2
        tail -n 20 "$CACHE/$name-configure.log" >&2 || true
        tail -n 20 "$CACHE/$name-make.log" >&2 || true
        tail -n 20 "$CACHE/$name-install.log" >&2 || true
        exit 1
    fi
    touch "$CACHE/.done-$name"
}

# zlib has its own (non-autotools) configure.
if [ ! -f "$CACHE/.done-zlib" ]; then
    echo "cairo: building zlib (static musl)"
    rm -rf "$SRC/zlib-$ZLIB_VER"
    tar -xf "$CACHE/zlib-$ZLIB_VER.tar.gz" -C "$SRC"
    if ! ( cd "$SRC/zlib-$ZLIB_VER" && \
           CC="$MUSL_CC" ./configure --prefix="$PREFIX" --static \
               >"$CACHE/zlib-configure.log" 2>&1 && \
           make -j"$JOBS" >"$CACHE/zlib-make.log" 2>&1 && \
           make install >"$CACHE/zlib-install.log" 2>&1 ); then
        echo "ERROR: zlib build failed; last log lines:" >&2
        tail -n 20 "$CACHE"/zlib-*.log >&2 || true
        exit 1
    fi
    touch "$CACHE/.done-zlib"
fi
build_lib libpng "libpng-$PNG_VER.tar.xz" "libpng-$PNG_VER" \
    --disable-shared --enable-static
build_lib expat "expat-$EXPAT_VER.tar.xz" "expat-$EXPAT_VER" \
    --disable-shared --enable-static --without-docbook \
    --without-examples --without-tests
build_lib freetype "freetype-$FT_VER.tar.xz" "freetype-$FT_VER" \
    --disable-shared --enable-static --with-zlib=yes \
    --with-png=yes --with-harfbuzz=no --with-brotli=no \
    --with-bzip2=no
build_lib pixman "pixman-$PIXMAN_VER.tar.gz" "pixman-$PIXMAN_VER" \
    --disable-shared --enable-static --disable-gtk \
    --disable-libpng
build_lib fontconfig "fontconfig-$FC_VER.tar.xz" \
    "fontconfig-$FC_VER" \
    --disable-shared --enable-static --disable-docs \
    --disable-cache-build \
    --with-expat-includes="$PREFIX/include" \
    --with-expat-lib="$PREFIX/lib" \
    --with-default-fonts=/usr/share/fonts
# fontconfig paths, declared: --with-default-fonts is only
# the guest fallback font dir substituted into fontconfig's
# generated template (no install write); the shipped
# /etc/fonts/fonts.conf names /usr/share/fonts itself. No
# --with-cache-dir: it defaults under localstatedir, i.e.
# $PREFIX/var/cache/fontconfig in staging (its install hook
# creates that dir, so a guest path like
# /home/.cache/fontconfig would be another host write);
# the guest cache dir comes from the shipped fonts.conf
# <cachedir>/home/.cache/fontconfig, created by cairo-test.
build_lib cairo "cairo-$CAIRO_VER.tar.xz" "cairo-$CAIRO_VER" \
    --disable-shared --enable-static \
    --enable-png=yes --enable-ft=yes --enable-fc=yes \
    --enable-xlib=no --enable-xlib-xrender=no --enable-xcb=no \
    --enable-xlib-xcb=no --enable-qt=no --enable-quartz=no \
    --enable-quartz-font=no --enable-quartz-image=no \
    --enable-win32=no --enable-win32-font=no --enable-os2=no \
    --enable-beos=no --enable-drm=no --enable-gallium=no \
    --enable-gl=no --enable-glesv2=no --enable-glesv3=no \
    --enable-cogl=no --enable-directfb=no --enable-vg=no \
    --enable-egl=no --enable-glx=no --enable-wgl=no \
    --enable-script=no --enable-ps=no --enable-pdf=no \
    --enable-svg=no --enable-test-surfaces=no --enable-tee=no \
    --enable-xml=no --enable-gobject=no --enable-trace=no \
    --enable-interpreter=no --enable-symbol-lookup=no

# Named test app, static musl. Link order: cairo -> pixman/
# fontconfig/freetype/png -> expat/zlib.
echo "cairo: linking cairo-test (static musl)"
"$MUSL_CC" -O2 -s -static -Wall -Wextra \
    -I"$PREFIX/include" -I"$PREFIX/include/cairo" \
    -I"$PREFIX/include/freetype2" \
    -I"$PREFIX/include/pixman-1" \
    -o "$OUT_BIN" "$HERE/cairo_test.c" \
    -L"$PREFIX/lib" -lcairo -lpixman-1 -lfontconfig \
    -lfreetype -lpng16 -lexpat -lz -lm -lpthread
if readelf -l "$OUT_BIN" 2>/dev/null | grep -q INTERP; then
    echo "ERROR: $OUT_BIN is not static (PT_INTERP)" >&2
    exit 1
fi

# Real font, extracted from the pinned zip, bytes pinned.
unzip -p "$CACHE/dejavu-fonts-ttf-$DEJAVU_VER.zip" \
    "dejavu-fonts-ttf-$DEJAVU_VER/ttf/DejaVuSans.ttf" \
    > "$OUT_FONT.tmp"
echo "$DEJAVU_FONT_SHA256  $OUT_FONT.tmp" | sha256sum -c - \
    >/dev/null || {
    echo "ERROR: DejaVuSans.ttf sha256 mismatch" >&2
    exit 1
}
mv "$OUT_FONT.tmp" "$OUT_FONT"

echo "$LIB_SUM" > "$STAMP"
echo "cairo: cairo $CAIRO_VER + pixman $PIXMAN_VER +" \
     "fontconfig $FC_VER + freetype $FT_VER + expat" \
     "$EXPAT_VER + libpng $PNG_VER + zlib $ZLIB_VER +" \
     "DejaVu $DEJAVU_VER static musl ready" \
     "($(wc -c <"$OUT_BIN") byte app," \
     "$(wc -c <"$OUT_FONT") byte font)"
