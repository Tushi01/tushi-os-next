#!/bin/busybox sh
# Real curl HTTPS proof on Tushi OS NEXT (SWARM3 track F),
# run by the M17 boot scenario (tests/boot_m9m10.py) through
# the interactive shell as:
#   run /bin/busybox sh /etc/curl-https-test.sh
# curl 8.11.1 static musl + mbedTLS 3.6.2 (M17 pin) against
# the local TLS peer harness (socket-netdev, gateway
# 10.0.2.2, DNS peer.test via DHCP resolv.conf):
#   :18086 cert peer.test signed by the build-time test CA
#   :18087 cert other.test signed by the test CA (wrong host)
#   :18088 cert peer.test signed by an untrusted rogue CA
# Verification is never disabled (no -k anywhere): the
# positive GET trusts the test CA explicitly via --cacert
# /etc/ssl/certs/tushi-test-ca.crt (public cert only, not in
# the default bundle); the default Mozilla bundle at
# /etc/ssl/certs/ca-certificates.crt must REJECT the same
# peer. Real internet egress is NOT TESTED.
# Prints CURL-HTTPS-<X> markers, exits 55 only if all passed;
# any failure prints CURL-HTTPS-FAIL <what> and exits 1.
BB=/bin/busybox
# Bounded waits: a hung peer must fail the proof, not hang
# the boot scenario (TCG TLS is slow, hence generous caps).
CURL="/bin/curl -sS --connect-timeout 30 --max-time 120"
TEST_CA=/etc/ssl/certs/tushi-test-ca.crt
BODY=/home/curl-https-body.txt
ERR=/home/curl-https-err.txt
export HOME=/home
export PATH=/bin

fail() {
    echo "CURL-HTTPS-FAIL $1"
    $BB rm -f "$BODY" "$ERR" 2>/dev/null
    exit 1
}

# ---- build identity: mbedTLS backend + https protocol ----
out=$(/bin/curl --version) || fail curl-version-exit
case "$out" in
    "curl 8.11.1"*"mbedTLS/3.6.2"*"Protocols: http https"*)
        echo "CURL-HTTPS-VERSION-OK" ;;
    *) fail "curl-version got=[$out]" ;;
esac
# Default Mozilla CA bundle shipped at the compiled-in path.
$BB grep -q "BEGIN CERTIFICATE" \
    /etc/ssl/certs/ca-certificates.crt || fail ca-bundle-missing
$BB grep -q "BEGIN CERTIFICATE" "$TEST_CA" || fail test-ca-missing
echo "CURL-CA-BUNDLE-OK"

# ---- positive: verified HTTPS GET, exact body + code ----
code=$($CURL --cacert "$TEST_CA" -o "$BODY" \
    -w '%{http_code}' https://peer.test:18086/curl-proof) || \
    fail "https-get exit code=[$code]"
[ "$code" = "200" ] || fail "https-get http_code=[$code]"
[ "$($BB cat "$BODY")" = "CURL-HTTPS-BODY-42" ] || \
    fail "https-body got=[$($BB cat "$BODY")]"
echo "CURL-HTTPS-GET-OK"

# ---- negative: wrong-host cert (valid CA, wrong SAN) ----
# curl exit 60 = CURLE_SSL_PEER_CERTIFICATE.
rc=0
$CURL --cacert "$TEST_CA" -o /dev/null \
    https://peer.test:18087/curl-proof 2>"$ERR" || rc=$?
[ "$rc" = "60" ] || \
    fail "wrong-host rc=$rc err=[$($BB cat "$ERR")]"
echo "CURL-HTTPS-WRONGHOST-REJECTED"

# ---- negative: cert from an untrusted CA ----
rc=0
$CURL --cacert "$TEST_CA" -o /dev/null \
    https://peer.test:18088/curl-proof 2>"$ERR" || rc=$?
[ "$rc" = "60" ] || \
    fail "untrusted rc=$rc err=[$($BB cat "$ERR")]"
echo "CURL-HTTPS-UNTRUSTED-REJECTED"

# ---- negative: default Mozilla bundle must not trust the
# harness test CA (proves the compiled-in bundle is loaded
# and the test CA is not silently in default trust) ----
rc=0
$CURL -o /dev/null \
    https://peer.test:18086/curl-proof 2>"$ERR" || rc=$?
[ "$rc" = "60" ] || \
    fail "default-bundle rc=$rc err=[$($BB cat "$ERR")]"
echo "CURL-HTTPS-DEFAULT-BUNDLE-REJECTS-TESTCA"

$BB rm -f "$BODY" "$ERR" || fail cleanup
echo "CURL-HTTPS-ALL-OK"
exit 55
