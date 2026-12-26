#!/bin/sh
# Build real upstream git (pinned release) as a static musl
# binary for Tushi OS NEXT (SWARM3 track B). No third-party
# source or binary is committed: official tarballs are fetched
# into the build cache, verified against the pinned SHA-256
# below, extracted there and built with musl-gcc -static.
# Licences: git is GPL-2.0-only, zlib is the zlib licence;
# see docs/THIRD-PARTY.md.
#
#   git  2.47.1 https://mirrors.edge.kernel.org/pub/software/scm/git/git-2.47.1.tar.xz
#   zlib 1.3.1  https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
# git SHA-256 cross-checked against the official
# https://www.kernel.org/pub/software/scm/git/sha256sums.asc;
# zlib SHA-256 is the official release tarball checksum.
# Verified on every build (cached or fresh); a mismatch or a
# blocked download fails the build loudly, never a skip.
#
# Minimal declared configuration (no fake completeness):
# only the single `git` binary is built (all core porcelain /
# plumbing subcommands are builtins dispatched internally);
# NO_CURL (no http/https transport), NO_EXPAT (no
# http-push), NO_OPENSSL (no credential helpers / send-email
# TLS), NO_GETTEXT, NO_ICONV, NO_PERL, NO_PYTHON, NO_TCLTK
# (no gitk/git-gui/send-email/svn/p4 scripts), NO_REGEX=
# NeedsStartEnd (musl regex lacks REG_STARTEND, so git's
# bundled regex is used). zlib is the only linked dependency,
# built static from the pinned tarball above. Templates /
# dashed external commands are not installed: the guest proof
# uses `git init --template=` and builtin subcommands only.
#
# Usage: build-git.sh <output-binary> <cache-dir>
# Env:   MUSL_CC        musl compiler (default musl-gcc)
#        GIT_TARBALL_DIR  directory with pre-fetched tarballs
#                       to copy from instead of downloading
#                       (still checksum-verified; offline/CI)
set -eu

GIT_VER=2.47.1
GIT_SHA256=f3d8f9bb23ae392374e91cd9d395970dabc5b9c5ee72f39884613cd84a6ed310
ZLIB_VER=1.3.1
ZLIB_SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23

OUT=$1
CACHE=$2
MUSL_CC=${MUSL_CC:-musl-gcc}
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

command -v "$MUSL_CC" >/dev/null 2>&1 || {
    echo "ERROR: $MUSL_CC not found. git needs the musl" >&2
    echo "toolchain: sudo apt-get install -y musl-tools" >&2
    exit 1
}
mkdir -p "$CACHE" "$(dirname -- "$OUT")"
CACHE=$(cd "$CACHE" && pwd)
case "$OUT" in
    /*) ;;
    *) OUT=$(pwd)/$OUT ;;
esac

# Rebuild when this script (versions/flags) changed, so an edit
# can never silently ship a stale binary.
STAMP=$CACHE/.git-stamp
SCRIPT_SUM=$(sha256sum "$HERE/build-git.sh" | cut -d' ' -f1)
if [ -f "$STAMP" ] && [ "$(cat "$STAMP")" = "$SCRIPT_SUM" ] && \
   [ -x "$OUT" ]; then
    echo "git: cached (git $GIT_VER + zlib $ZLIB_VER static musl)"
    exit 0
fi

fetch() { # url file sha256
    if [ -n "${GIT_TARBALL_DIR:-}" ] && \
       [ -f "$GIT_TARBALL_DIR/$2" ]; then
        cp "$GIT_TARBALL_DIR/$2" "$CACHE/$2"
    elif [ ! -f "$CACHE/$2" ]; then
        echo "git: fetching $1"
        if command -v curl >/dev/null 2>&1; then
            curl -fsSL --retry 3 -o "$CACHE/$2.tmp" "$1"
        elif command -v wget >/dev/null 2>&1; then
            wget -q -O "$CACHE/$2.tmp" "$1"
        else
            echo "ERROR: need curl or wget to fetch $2, or set" >&2
            echo "GIT_TARBALL_DIR=/path/to/tarballs" >&2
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

fetch "https://mirrors.edge.kernel.org/pub/software/scm/git/git-$GIT_VER.tar.xz" \
    "git-$GIT_VER.tar.xz" "$GIT_SHA256"
fetch "https://github.com/madler/zlib/releases/download/v$ZLIB_VER/zlib-$ZLIB_VER.tar.gz" \
    "zlib-$ZLIB_VER.tar.gz" "$ZLIB_SHA256"

JOBS=$(nproc 2>/dev/null || echo 2)

# zlib: static only, into a cache-local prefix git links via
# ZLIB_PATH. No shared lib is produced or shipped.
echo "git: building zlib $ZLIB_VER (static musl)"
rm -rf "$CACHE/zlib-$ZLIB_VER" "$CACHE/zlib-prefix"
tar -xf "$CACHE/zlib-$ZLIB_VER.tar.gz" -C "$CACHE"
if ! ( cd "$CACHE/zlib-$ZLIB_VER" && \
       CC="$MUSL_CC" CFLAGS=-O2 \
       ./configure --static --prefix="$CACHE/zlib-prefix" \
           >"$CACHE/zlib-configure.log" 2>&1 && \
       make -j"$JOBS" >"$CACHE/zlib-make.log" 2>&1 && \
       make install >"$CACHE/zlib-install.log" 2>&1 ); then
    echo "ERROR: zlib build failed; last log lines:" >&2
    tail -n 20 "$CACHE/zlib-configure.log" >&2 || true
    tail -n 20 "$CACHE/zlib-make.log" >&2 || true
    exit 1
fi

# git: single binary target only (builtins); see header for
# the declared NO_* configuration.
echo "git: building git $GIT_VER (static musl, NO_CURL/NO_EXPAT/NO_OPENSSL)"
rm -rf "$CACHE/git-$GIT_VER"
tar -xf "$CACHE/git-$GIT_VER.tar.xz" -C "$CACHE"
if ! ( cd "$CACHE/git-$GIT_VER" && \
       make -j"$JOBS" git \
           CC="$MUSL_CC" CFLAGS=-O2 LDFLAGS="-static -s" \
           NO_CURL=YesPlease NO_EXPAT=YesPlease \
           NO_GETTEXT=YesPlease NO_ICONV=YesPlease \
           NO_OPENSSL=YesPlease NO_PERL=YesPlease \
           NO_PYTHON=YesPlease NO_TCLTK=YesPlease \
           NO_REGEX=NeedsStartEnd \
           NO_INSTALL_HARDLINKS=YesPlease \
           ZLIB_PATH="$CACHE/zlib-prefix" prefix=/usr \
           >"$CACHE/git-make.log" 2>&1 ); then
    echo "ERROR: git build failed; last log lines:" >&2
    tail -n 30 "$CACHE/git-make.log" >&2 || true
    exit 1
fi
cp "$CACHE/git-$GIT_VER/git" "$OUT"
chmod +x "$OUT"
# Static proof: no PT_INTERP in the shipped binary.
if readelf -l "$OUT" 2>/dev/null | grep -q INTERP; then
    echo "ERROR: $OUT is not static (PT_INTERP)" >&2
    exit 1
fi
echo "$SCRIPT_SUM" > "$STAMP"
echo "git: $OUT ($(wc -c <"$OUT") bytes) git $GIT_VER" \
     "+ zlib $ZLIB_VER static musl ready"
