#!/bin/sh
# Fetch pinned third-party app sources (Lua, SQLite) into a
# build directory and verify them against published checksums.
# Sources are NOT committed to the repository (build/ is
# gitignored); this script is the reproducible recipe.
#
#   Lua 5.4.8 (MIT license)
#     https://www.lua.org/ftp/lua-5.4.8.tar.gz
#     sha256 from the official lua-l release announcement.
#   SQLite 3.50.4 amalgamation (public domain)
#     https://www.sqlite.org/2025/sqlite-amalgamation-3500400.zip
#     sha256 of the zip pinned here; sha3-256 of sqlite3.c
#     from the official release log
#     https://www.sqlite.org/releaselog/3_50_4.html
#
# Usage: fetch.sh <dest-dir>
# Idempotent: a cached archive with a matching checksum is
# reused without network. A checksum mismatch is a hard
# failure, never a silent fallback. If the network is blocked,
# the declared fallback is the distro source package
# (`apt-get source lua5.4 sqlite3`, versions then differ and
# must be re-pinned in docs/LINUX_APPLICATION_MATRIX.md);
# it is not used automatically.
set -eu

DEST=${1:?usage: fetch.sh <dest-dir>}
mkdir -p "$DEST"
DEST=$(cd "$DEST" && pwd)

LUA_VER=5.4.8
LUA_TARBALL=lua-$LUA_VER.tar.gz
LUA_URL=https://www.lua.org/ftp/$LUA_TARBALL
LUA_SHA256=4f18ddae154e793e46eeab727c59ef1c0c0c2b744e7b94219710d76f530629ae

SQLITE_VER=3.50.4
SQLITE_ZIP=sqlite-amalgamation-3500400.zip
SQLITE_URL=https://www.sqlite.org/2025/$SQLITE_ZIP
SQLITE_SHA256=1d3049dd0f830a025a53105fc79fd2ab9431aea99e137809d064d8ee8356b032
SQLITE3C_SHA3=9145255e83da6529e70121ee4d7a4c88fe83ca4511da0c9ed13d10842df36782

fetch() { # url file sha256
    if [ -f "$DEST/$2" ] && \
       echo "$3  $DEST/$2" | sha256sum -c - >/dev/null 2>&1; then
        echo "apps-fetch: cached $2 (sha256 ok)"
        return
    fi
    echo "apps-fetch: downloading $1"
    curl -fL --retry 3 -o "$DEST/$2.tmp" "$1"
    echo "$3  $DEST/$2.tmp" | sha256sum -c -
    mv "$DEST/$2.tmp" "$DEST/$2"
}

fetch "$LUA_URL" "$LUA_TARBALL" "$LUA_SHA256"
fetch "$SQLITE_URL" "$SQLITE_ZIP" "$SQLITE_SHA256"

if [ ! -f "$DEST/lua-$LUA_VER/src/lua.c" ]; then
    tar -xzf "$DEST/$LUA_TARBALL" -C "$DEST"
fi
if [ ! -f "$DEST/sqlite-amalgamation-3500400/sqlite3.c" ]; then
    unzip -q -o "$DEST/$SQLITE_ZIP" -d "$DEST"
fi

# Official authenticity check for the amalgamation itself.
python3 - "$DEST/sqlite-amalgamation-3500400/sqlite3.c" \
    "$SQLITE3C_SHA3" <<'PYEOF'
import hashlib, sys
data = open(sys.argv[1], "rb").read()
got = hashlib.sha3_256(data).hexdigest()
if got != sys.argv[2]:
    sys.exit(f"apps-fetch: sqlite3.c sha3-256 mismatch: {got}")
print("apps-fetch: sqlite3.c sha3-256 ok (official releaselog)")
PYEOF

echo "apps-fetch: Lua $LUA_VER + SQLite $SQLITE_VER ready in $DEST"
