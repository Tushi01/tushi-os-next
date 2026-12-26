#!/bin/busybox sh
# BusyBox applet proof on Tushi OS NEXT, run by the M6 kernel
# self-test as: busybox sh /etc/busybox-test.sh (uid/gid 1000).
# Every applet is a real execve of /bin/busybox (no
# prefer-applets/standalone shell in the config), exercised on
# real files under /home/bbtest, with output and exit code
# asserted. Prints one BUSYBOX-<APPLET>-OK marker per applet and
# exits 48 only if everything passed; any failure prints
# BUSYBOX-FAIL <applet> and exits 1. Cleans up after itself so
# the frame-leak accounting and later boots see a clean /home.
BB=/bin/busybox
DIR=/home/bbtest

fail() {
    echo "BUSYBOX-FAIL $1"
    cd /home 2>/dev/null
    $BB rm -rf "$DIR" 2>/dev/null
    exit 1
}
# eq <applet> <expected> <actual>
eq() {
    [ "$2" = "$3" ] || fail "$1 expected=[$2] got=[$3]"
    echo "BUSYBOX-$1-OK"
}

cd /home || fail cd-home
$BB rm -rf "$DIR" || fail rm-stale

# sh -c: arithmetic, pipe and command substitution in a child sh.
out=$($BB sh -c 'echo inner-$((6*7))') || fail sh-exit
eq SH "inner-42" "$out"
out=$($BB sh -c 'echo abc | /bin/busybox tr a-z A-Z') || fail sh-pipe
eq SH-PIPE "ABC" "$out"

out=$($BB echo hello busybox) || fail echo-exit
eq ECHO "hello busybox" "$out"

out=$($BB printf 'n=%d s=%s\n' 42 ok) || fail printf-exit
eq PRINTF "n=42 s=ok" "$out"

$BB mkdir "$DIR" || fail mkdir
$BB mkdir "$DIR/sub" || fail mkdir-sub
echo "BUSYBOX-MKDIR-OK"
cd "$DIR" || fail cd-dir

out=$($BB pwd) || fail pwd-exit
eq PWD "$DIR" "$out"

$BB printf 'alpha\nbeta\ngamma\n' > data.txt || fail redirect
out=$($BB cat data.txt) || fail cat-exit
eq CAT "alpha
beta
gamma" "$out"

out=$($BB head -n 2 data.txt) || fail head-exit
eq HEAD "alpha
beta" "$out"

out=$($BB tail -n 1 data.txt) || fail tail-exit
eq TAIL "gamma" "$out"

out=$($BB wc -l < data.txt) || fail wc-exit
# wc pads the count; strip spaces with tr.
out=$(echo "$out" | $BB tr -d ' ')
eq WC "3" "$out"

out=$($BB grep beta data.txt) || fail grep-exit
eq GREP "beta" "$out"
$BB grep -q delta data.txt && fail grep-nomatch-exit
echo "BUSYBOX-GREP-NOMATCH-OK"

out=$($BB sed 's/beta/BETA/' data.txt) || fail sed-exit
eq SED "alpha
BETA
gamma" "$out"

$BB cp data.txt copy.txt || fail cp
out=$($BB cat copy.txt) || fail cp-cat
eq CP "alpha
beta
gamma" "$out"

$BB mv copy.txt moved.txt || fail mv
$BB test -f moved.txt || fail mv-test
$BB test ! -e copy.txt || fail mv-test-old
echo "BUSYBOX-MV-OK"

out=$($BB ls) || fail ls-exit
case "$out" in
    *data.txt*moved.txt*sub*) echo "BUSYBOX-LS-OK" ;;
    *) fail "ls got=[$out]" ;;
esac
out=$($BB ls -l data.txt) || fail ls-l-exit
case "$out" in
    *data.txt*) echo "BUSYBOX-LS-L-OK" ;;
    *) fail "ls-l got=[$out]" ;;
esac

$BB test -d sub || fail test-dir
$BB test 7 -gt 3 || fail test-num
$BB test "x" = "x" || fail test-str
echo "BUSYBOX-TEST-OK"

$BB true || fail true-exit
$BB false && fail false-exit
echo "BUSYBOX-TRUE-FALSE-OK"

out=$($BB env BBVAR=xyz42 $BB sh -c 'echo $BBVAR') || fail env-exit
eq ENV "xyz42" "$out"

out=$($BB id -u) || fail id-exit
eq ID "1000" "$out"
out=$($BB id) || fail id-full-exit
case "$out" in
    uid=1000*) echo "BUSYBOX-ID-FULL-OK" ;;
    *) fail "id-full got=[$out]" ;;
esac

out=$($BB uname -s) || fail uname-exit
eq UNAME "TushiOS" "$out"
out=$($BB uname -m) || fail uname-m-exit
eq UNAME-M "x86_64" "$out"
out=$($BB uname -r) || fail uname-r-exit
eq UNAME-R "0.14.0" "$out"

# date: assert ISO shape and a sane epoch, never an exact clock.
out=$($BB date +%Y-%m-%d) || fail date-exit
case "$out" in
    [0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9])
        echo "BUSYBOX-DATE-OK $out" ;;
    *) fail "date got=[$out]" ;;
esac
out=$($BB date +%s) || fail date-s-exit
case "$out" in
    ''|*[!0-9]*) fail "date-s got=[$out]" ;;
    *) [ "$out" -gt 1000000000 ] || fail "date-s small=[$out]"
       echo "BUSYBOX-DATE-S-OK" ;;
esac

# touch: real TushiFS timestamps via utimensat. -t sets an
# exact old time, plain touch moves it to now, -r copies a
# reference file's times. BusyBox test -ot/-nt compares
# st_mtime SECONDS only (coreutils/test.c FILOT/FILNT), so
# every -ot/-nt assert here uses fixed stamps years apart:
# "sleep 0.05 then compare" only passed when a second
# boundary fell in between (same phase bug as the tar
# mtime-restore assert in tools-test.sh). Plain touch is
# proven to land on "now" by a date window instead.
$BB touch newfile || fail touch-create
$BB test -f newfile || fail touch-create-test
echo "BUSYBOX-TOUCH-OK"
$BB touch -t 200001010000.00 data.txt || fail touch-t-data
$BB touch -t 199901010000.00 oldfile || fail touch-t
$BB test oldfile -ot data.txt || fail touch-t-ot
echo "BUSYBOX-TOUCH-T-OK"
$BB touch oldfile || fail touch-now
$BB test oldfile -nt data.txt || fail touch-now-nt
now_s=$($BB date +%s) || fail touch-now-date
mt_s=$($BB date -r oldfile +%s) || fail touch-now-date-r
[ $((now_s - mt_s)) -ge 0 ] && [ $((now_s - mt_s)) -le 10 ] || \
    fail "touch-now-window now=$now_s mtime=$mt_s"
echo "BUSYBOX-TOUCH-NOW-OK"
$BB touch reffile || fail touch-ref-create
$BB touch -r data.txt reffile || fail touch-r
$BB test ! reffile -nt data.txt || fail touch-r-nt
$BB test ! reffile -ot data.txt || fail touch-r-ot
echo "BUSYBOX-TOUCH-R-OK"
$BB rm newfile oldfile reffile || fail touch-rm

$BB rm moved.txt || fail rm
$BB test ! -e moved.txt || fail rm-test
echo "BUSYBOX-RM-OK"

cd /home || fail cd-back
$BB rm -rf "$DIR" || fail rm-rf
$BB test ! -e "$DIR" || fail rm-rf-test
echo "BUSYBOX-RM-RF-OK"

echo "BUSYBOX-ALL-OK"
exit 48
