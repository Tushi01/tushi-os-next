#!/bin/busybox sh
# Real upstream tools proof on Tushi OS NEXT (SWARM2 track D),
# run by the M6 kernel self-test as:
#   busybox sh /etc/tools-test.sh   (uid/gid 1000)
# GNU make 4.4.1 builds a real Makefile (recipes executed by
# BusyBox ash via SHELL/.SHELLFLAGS), GNU tar 1.35 + gzip 1.13
# create/list/extract an archive with byte-exact verification,
# curl 8.11.1 + mbedTLS 3.6.2 fetches HTTP from the one-shot
# loopback server /bin/tools-httpd (verified HTTPS vs the
# local TLS peer is curl-https-test.sh in the M17 scenario).
# All four are unmodified
# upstream static-musl binaries from build-tools.sh.
# Prints TOOLS-<X>-OK markers, exits 54 only if all passed;
# any failure prints TOOLS-FAIL <what> and exits 1. Cleans up
# after itself so frame-leak accounting sees a clean /home.
BB=/bin/busybox
DIR=/home/tooltest
export HOME=/home
export PATH=/bin

fail() {
    echo "TOOLS-FAIL $1"
    cd /home 2>/dev/null
    $BB rm -rf "$DIR" 2>/dev/null
    exit 1
}
# eq <what> <expected> <actual>
eq() {
    [ "$2" = "$3" ] || fail "$1 expected=[$2] got=[$3]"
}

cd /home || fail cd-home
$BB rm -rf "$DIR" || fail rm-stale
$BB mkdir "$DIR" || fail mkdir
cd "$DIR" || fail cd-dir

# ---- versions (named upstream releases) ----
out=$(/bin/make --version) || fail make-version-exit
case "$out" in
    "GNU Make 4.4.1"*) echo "TOOLS-MAKE-VERSION-OK" ;;
    *) fail "make-version got=[$out]" ;;
esac
out=$(/bin/tar --version) || fail tar-version-exit
case "$out" in
    "tar (GNU tar) 1.35"*) echo "TOOLS-TAR-VERSION-OK" ;;
    *) fail "tar-version got=[$out]" ;;
esac
out=$(/bin/gzip --version) || fail gzip-version-exit
case "$out" in
    "gzip 1.13"*) echo "TOOLS-GZIP-VERSION-OK" ;;
    *) fail "gzip-version got=[$out]" ;;
esac
out=$(/bin/curl --version) || fail curl-version-exit
case "$out" in
    "curl 8.11.1"*"mbedTLS/3.6.2"*"Protocols: http https"*)
        echo "TOOLS-CURL-VERSION-OK" ;;
    *) fail "curl-version got=[$out]" ;;
esac

# ---- GNU make: real Makefile, ash recipes ----
$BB mkdir build || fail mkdir-build
cd build || fail cd-build
$BB printf 'int hello;\n' > hello.c || fail src-hello
$BB printf 'int main;\n' > main.c || fail src-main
{
    $BB printf '%s\n' \
        'SHELL = /bin/busybox' \
        '.SHELLFLAGS = sh -c' \
        'BB = /bin/busybox' \
        'SRC = $(sort $(wildcard *.c))' \
        'OBJ = $(SRC:.c=.o)' \
        'all: app.txt' \
        'app.txt: $(OBJ)'
    $BB printf '\t%s\n' \
        '$(BB) cat $(OBJ) > $@' \
        '$(BB) echo built >> runs.log'
    $BB printf '%s\n' '%.o: %.c'
    $BB printf '\t%s\n' \
        '$(BB) printf "obj:%s\n" $< > $@'
    $BB printf '%s\n' '.PHONY: check bad' 'check: app.txt'
    $BB printf '\t%s\n' \
        '$(BB) grep -q obj:hello.c app.txt' \
        '$(BB) grep -q obj:main.c app.txt'
    $BB printf '%s\n' 'bad:'
    $BB printf '\t%s\n' '$(BB) false'
} > Makefile || fail write-makefile

out=$(/bin/make) || fail "make-build exit out=[$out]"
eq make-app "obj:hello.c
obj:main.c" "$($BB cat app.txt)"
eq make-runs "built" "$($BB cat runs.log)"
/bin/make check || fail make-check
echo "TOOLS-MAKE-BUILD-OK"

# Second run: everything up to date, recipe NOT re-executed.
out=$(/bin/make) || fail make-second-exit
case "$out" in
    *"up to date"*|*"Nothing to be done"*)
        echo "TOOLS-MAKE-UPTODATE-OK" ;;
    *) fail "make-second out=[$out]" ;;
esac
eq make-runs-still "built" "$($BB cat runs.log)"

# Real mtime-driven rebuild: touch hello.c (BusyBox touch ->
# utimensat on real TushiFS timestamps) after a sleep past
# the 10 ms clock grain; only hello.o + app.txt rebuild,
# main.o is left alone, and a further run is up to date.
# Phase-safe unlike the tar assert below: GNU make compares
# st_mtim nanoseconds (kernel stat reports the 10 ms grain
# in tv_nsec), and the 50 ms sleep is 5 grains, so the
# touched source is strictly newer on every run.
$BB sleep 0.05 || fail make-touch-sleep
$BB touch hello.c || fail make-touch
out=$(/bin/make) || fail "make-rebuild out=[$out]"
case "$out" in
    *hello.o*) echo "TOOLS-MAKE-MTIME-OK" ;;
    *) fail "make-rebuild-no-hello-o out=[$out]" ;;
esac
case "$out" in
    *"> main.o"*) fail "make-rebuild-main-rebuilt out=[$out]" ;;
esac
eq make-runs-2 "built
built" "$($BB cat runs.log)"
echo "TOOLS-MAKE-REBUILD-OK"
out=$(/bin/make) || fail make-third-exit
case "$out" in
    *"up to date"*|*"Nothing to be done"*)
        echo "TOOLS-MAKE-UPTODATE2-OK" ;;
    *) fail "make-third out=[$out]" ;;
esac
eq make-runs-still-2 "built
built" "$($BB cat runs.log)"

# Parallel build from clean objects (jobserver).
$BB rm -f hello.o main.o app.txt || fail make-clean
out=$(/bin/make -j2) || fail "make-parallel out=[$out]"
eq make-parallel-app "obj:hello.c
obj:main.c" "$($BB cat app.txt)"
echo "TOOLS-MAKE-PARALLEL-OK"

# Failing recipe propagates as make failure (exit 2).
/bin/make bad 2>/dev/null && fail make-bad-exit
echo "TOOLS-MAKE-FAILPROP-OK"
cd "$DIR" || fail cd-back-1

# ---- GNU tar + gzip: create/list/extract, byte-exact ----
$BB mkdir tree || fail mkdir-tree
$BB mkdir tree/sub || fail mkdir-tree-sub
$BB printf 'alpha\nbeta\ngamma\n' > tree/a.txt || fail tree-a
# Binary payload: A 0x01 B 0x02 0xff Z \n = 7 bytes.
$BB printf 'A\001B\002\377Z\n' > tree/sub/b.bin || fail tree-b
$BB printf 'deep\n' > tree/sub/c.txt || fail tree-c

# Stamp tree/a.txt with a fixed old mtime before archiving:
# ustar stores mtime in whole seconds and BusyBox test
# -ot/-nt compares st_mtime seconds only (coreutils/test.c
# FILOT/FILNT), so "write, sleep 0.05, archive" only passed
# when a wall-clock second boundary happened to fall between
# the write and arc.tar closing -- on a fast host it usually
# does not (PR #19 CI + local repro: TOOLS-FAIL
# tar-mtime-restore, M6 abort, desktop still launched).
# A fixed stamp makes the restore assert deterministic and
# stronger: the extracted file must carry exactly this old
# time, not merely "older than the archive by phase luck".
$BB touch -t 200001010000.00 tree/a.txt || fail tar-touch-old
/bin/tar --sort=name -cf arc.tar tree || fail tar-create
out=$(/bin/tar -tf arc.tar) || fail tar-list-exit
eq tar-list "tree/
tree/a.txt
tree/sub/
tree/sub/b.bin
tree/sub/c.txt" "$out"
echo "TOOLS-TAR-CREATE-OK"

# gzip standalone roundtrip of the archive bytes.
/bin/gzip -n -c arc.tar > arc.tar.gz || fail gzip-create
/bin/gzip -t arc.tar.gz || fail gzip-test
/bin/gzip -dc arc.tar.gz > arc-roundtrip.tar || fail gzip-decompress
sz1=$($BB wc -c < arc.tar); sz1=$(echo $sz1)
sz2=$($BB wc -c < arc-roundtrip.tar); sz2=$(echo $sz2)
eq gzip-roundtrip-size "$sz1" "$sz2"
out=$(/bin/gzip -dc arc.tar.gz | /bin/tar -tf -) || fail gzip-pipe
case "$out" in
    *tree/sub/b.bin*) echo "TOOLS-GZIP-OK" ;;
    *) fail "gzip-pipe out=[$out]" ;;
esac
# Corrupt gzip input is refused, not silently accepted.
$BB printf 'not a gzip stream at all........' > bad.gz || fail bad-gz
/bin/gzip -t bad.gz 2>/dev/null && fail gzip-corrupt-accepted
echo "TOOLS-GZIP-CORRUPT-OK"

# Compressed archive through explicit tar|gzip pipes, extract
# to a fresh dir, then GNU tar --diff byte-compares the
# extracted tree against the original archive and contents are
# asserted exactly. (tar -I is NOT used: GNU tar runs the
# compression program via a hardcoded /bin/sh -c, and the
# guest /bin/sh is the native Tushi shell, not POSIX; -I
# therefore produces a plain archive in-guest. Declared in
# the matrix, not silently skipped.)
/bin/tar -cf - tree | /bin/gzip -n > arc.tgz || fail tar-gzip-create
/bin/gzip -t arc.tgz || fail tar-gzip-verify
$BB mkdir out || fail mkdir-out
# No -m: GNU tar restores archived mtimes through utimensat
# on real TushiFS timestamps and must exit 0; the extracted
# a.txt then carries its archived (older) mtime, not now.
/bin/gzip -dc arc.tgz | /bin/tar -xf - -C out || fail tar-extract
$BB test out/tree/a.txt -ot arc.tar || fail tar-mtime-restore
# Restored stamp equals the archived one (second grain, the
# ustar/BusyBox-test resolution): neither older nor newer
# than the still-present original tree/a.txt.
$BB test ! out/tree/a.txt -ot tree/a.txt || fail tar-mtime-too-old
$BB test ! out/tree/a.txt -nt tree/a.txt || fail tar-mtime-too-new
echo "TOOLS-TAR-MTIME-OK"
(cd out && /bin/tar -df ../arc.tar) || fail tar-diff
eq tar-extract-a "alpha
beta
gamma" "$($BB cat out/tree/a.txt)"
sz=$($BB wc -c < out/tree/sub/b.bin); sz=$(echo $sz)
eq tar-extract-bin-size "7" "$sz"
eq tar-extract-c "deep" "$($BB cat out/tree/sub/c.txt)"
echo "TOOLS-TAR-EXTRACT-OK"
echo "TOOLS-TAR-GZIP-OK"

# ---- curl: loopback HTTP fetch ----
/bin/tools-httpd "$DIR/httpd.ready" > httpd.log 2>&1 &
httpd_pid=$!
n=0
while [ ! -f httpd.ready ]; do
    n=$((n + 1))
    [ "$n" -lt 100000 ] || fail httpd-never-ready
done
code=$(/bin/curl -sS -o fetched.txt -w '%{http_code}' \
    http://127.0.0.1:18080/tools-proof) || \
    fail "curl-fetch code=[$code] log=[$($BB cat httpd.log)]"
eq curl-http-code "200" "$code"
eq curl-body "TOOLS-HTTP-BODY-42" "$($BB cat fetched.txt)"
wait $httpd_pid || fail "httpd-exit log=[$($BB cat httpd.log)]"
case "$($BB cat httpd.log)" in
    *TOOLS-HTTPD-OK*) echo "TOOLS-CURL-HTTP-OK" ;;
    *) fail "httpd-log=[$($BB cat httpd.log)]" ;;
esac
# Default Mozilla CA bundle present at the compiled-in path
# (verified HTTPS itself is proven in the M17 scenario, which
# has the TLS peer; M6 has no network peer).
$BB grep -q "BEGIN CERTIFICATE" \
    /etc/ssl/certs/ca-certificates.crt || fail ca-bundle
echo "TOOLS-CURL-CA-BUNDLE-OK"

cd /home || fail cd-back-2
$BB rm -rf "$DIR" || fail rm-rf
$BB test ! -e "$DIR" || fail rm-rf-test

echo "TOOLS-ALL-OK"
exit 54
