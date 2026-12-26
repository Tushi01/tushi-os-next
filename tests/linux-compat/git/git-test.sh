#!/bin/busybox sh
# Real upstream git proof on Tushi OS NEXT (SWARM3 track B),
# run by the M6 kernel self-test as:
#   busybox sh /etc/git-test.sh   (uid/gid 1000)
# git 2.47.1 + zlib 1.3.1, unmodified upstream static-musl
# single binary from build-git.sh (NO_CURL/NO_EXPAT/
# NO_OPENSSL/NO_GETTEXT/NO_PERL/NO_PYTHON/NO_TCLTK declared
# there; builtin subcommands only, no templates installed).
# Exercises a real repository on TushiFS: init, config user,
# add, status, commit, log, clean status, diff, branch,
# checkout, second commit, fast-forward merge, fsck, and the
# honest https-transport refusal. Output/exit asserted per
# step; prints GIT-<X>-OK markers, exits 55 only if all
# passed; any failure prints GIT-FAIL <what> and exits 1.
# Cleans up after itself so frame-leak accounting sees a
# clean /home.
BB=/bin/busybox
GIT=/bin/git
DIR=/home/gittest
export HOME=/home
export PATH=/bin
export GIT_CONFIG_NOSYSTEM=1
export GIT_PAGER=cat
export PAGER=cat
export TERM=dumb

fail() {
    echo "GIT-FAIL $1"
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

# ---- version (named upstream release) ----
out=$($GIT --version) || fail version-exit
eq version "git version 2.47.1" "$out"
echo "GIT-VERSION-OK"

# ---- init (no templates installed: --template= declared) ----
out=$($GIT init -b main --template= repo) || \
    fail "init out=[$out]"
case "$out" in
    *"Initialized empty Git repository"*) ;;
    *) fail "init-out got=[$out]" ;;
esac
cd repo || fail cd-repo
eq head-ref "ref: refs/heads/main" "$($BB cat .git/HEAD)"
echo "GIT-INIT-OK"

# ---- config user (local, read back exactly) ----
$GIT config user.name "Tushi Test" || fail config-name
$GIT config user.email "tushi@example.invalid" || fail config-email
$GIT config gc.auto 0 || fail config-gc
eq config-name-read "Tushi Test" "$($GIT config user.name)"
eq config-email-read "tushi@example.invalid" \
    "$($GIT config user.email)"
echo "GIT-CONFIG-OK"

# ---- add + status (staged) + commit + log ----
$BB printf 'hello tushi\nsecond line\n' > hello.txt || fail write-hello
$BB mkdir sub || fail mkdir-sub
$BB printf 'deep\n' > sub/deep.txt || fail write-deep
$GIT add hello.txt sub/deep.txt || fail add
out=$($GIT status --porcelain) || fail status-staged-exit
eq status-staged "A  hello.txt
A  sub/deep.txt" "$out"
echo "GIT-ADD-OK"

out=$($GIT commit -m "first commit") || fail "commit out=[$out]"
case "$out" in
    *"[main (root-commit)"*"first commit"*) ;;
    *) fail "commit-out got=[$out]" ;;
esac
echo "GIT-COMMIT-OK"

eq log-subject "first commit" \
    "$($GIT log -1 --format=%s)"
eq log-author "Tushi Test <tushi@example.invalid>" \
    "$($GIT log -1 --format='%an <%ae>')"
eq cat-file-type "commit" "$($GIT cat-file -t HEAD)"
head1=$($GIT rev-parse HEAD) || fail rev-parse
[ "${#head1}" -eq 40 ] || fail "rev-parse-len got=[$head1]"
echo "GIT-LOG-OK"

# ---- clean status after commit ----
out=$($GIT status --porcelain) || fail status-clean-exit
eq status-porcelain-clean "" "$out"
out=$($GIT status) || fail status-exit
case "$out" in
    *"nothing to commit, working tree clean"*) ;;
    *) fail "status-clean got=[$out]" ;;
esac
echo "GIT-STATUS-CLEAN-OK"

# ---- diff of an unstaged change, then restore ----
$BB printf 'hello tushi\nsecond line\nthird line\n' \
    > hello.txt || fail write-hello2
out=$($GIT diff) || fail diff-exit
case "$out" in
    *"+third line"*) ;;
    *) fail "diff got=[$out]" ;;
esac
eq status-modified " M hello.txt" "$($GIT status --porcelain)"
echo "GIT-DIFF-OK"
$GIT checkout -- hello.txt || fail checkout-restore
eq hello-restored "hello tushi
second line" "$($BB cat hello.txt)"
eq status-clean-again "" "$($GIT status --porcelain)"

# ---- branch + checkout + second commit + merge ----
$GIT branch feature || fail branch
out=$($GIT branch --format='%(refname:short)') || fail branch-list
eq branch-list "feature
main" "$out"
$GIT checkout feature || fail checkout-feature
eq branch-current "feature" \
    "$($GIT rev-parse --abbrev-ref HEAD)"
$BB printf 'feature work\n' > feature.txt || fail write-feature
$GIT add feature.txt || fail add-feature
$GIT commit -m "feature commit" >/dev/null || fail commit-feature
echo "GIT-BRANCH-OK"

$GIT checkout main || fail checkout-main
$BB test ! -e feature.txt || fail feature-file-on-main
eq log-count-main "1" "$($GIT rev-list --count HEAD)"
out=$($GIT merge feature) || fail "merge out=[$out]"
case "$out" in
    *"Fast-forward"*) ;;
    *) fail "merge-out got=[$out]" ;;
esac
eq feature-after-merge "feature work" "$($BB cat feature.txt)"
eq log-count-merged "2" "$($GIT rev-list --count HEAD)"
eq log-subjects "feature commit
first commit" "$($GIT log --format=%s)"
eq status-clean-merged "" "$($GIT status --porcelain)"
echo "GIT-CHECKOUT-MERGE-OK"

# ---- object store integrity (zlib objects on TushiFS) ----
$GIT fsck --strict >/dev/null 2>&1 || fail fsck
echo "GIT-FSCK-OK"

# ---- honest limit: no https transport in this build ----
# NO_CURL: git-remote-https is not built/installed, so clone
# over https must fail immediately, never fake a fetch.
cd "$DIR" || fail cd-back
$GIT clone https://example.invalid/repo.git cloned \
    >/dev/null 2>&1 && fail https-clone-accepted
echo "GIT-NO-HTTPS-OK"

cd /home || fail cd-back-2
$BB rm -rf "$DIR" || fail rm-rf
$BB test ! -e "$DIR" || fail rm-rf-test

echo "GIT-ALL-OK"
exit 55
