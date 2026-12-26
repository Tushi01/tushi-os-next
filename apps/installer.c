/* installer — Tushi OS NEXT installer (M10), ring 3.
 *
 * Usage: installer <disk-index> --yes [username]
 *
 * DESTRUCTIVE to the target disk: writes a GPT with a 40 MiB ESP
 * (FAT32: EFI/BOOT/BOOTX64.EFI, KERNEL.ELF slot A, TUSHI.CFG) and a
 * TushiFS root partition with /bin, /lib, /etc, the initial user
 * config and the real Linux userspace the live system carries
 * (BusyBox + applet links, GNU make/tar/gzip, curl HTTPS + CA
 * bundle, Lua, SQLite, CPython 3.12 + stdlib zip, git, cairo/
 * fontconfig + DejaVu font, system glibc tools, ld-musl/libc.so,
 * ld-linux + glibc libraries: SWARM3 track D, extended at
 * integration onto the python/git/cairo/curl-https base).
 * Payloads come from the live filesystem
 * (install dir for bootloader+kernel, bin/lib dirs for the
 * system). Refuses to run without
 * --yes (explicit confirmation), on the mounted root disk, or as
 * non-root (the kernel enforces root on raw disk syscalls too).
 * Only ever point this at a virtual disk you intend to erase. */
#include "tushi.h"
#include "disk_shim.h"
#include "fat32.h"
#include "tushifs.h"
#include "gpt.h"

#define ESP_LBA 2048u
#define ESP_SECTORS (40u * 2048u) /* 40 MiB, above FAT32 minimum */
#define ROOT_LBA (ESP_LBA + ESP_SECTORS)

static int fail(const char *msg)
{
    printf("INSTALL-FAIL %s\n", msg);
    return 1;
}

/* TushiFS timestamp clock: RTC anchored to the PIT tick at
 * first use (same scheme as the kernel realtime), so files
 * the installer writes carry real install-time a/m/c. */
static void installer_clock(void *ctx, tushifs_time_t *out)
{
    static int64_t base_sec;
    static uint64_t base_ticks;
    static int anchored;
    tushi_time_t tm;
    (void)ctx;
    time_now(&tm);
    if (!anchored) {
        int64_t y = (int64_t)tm.year - (tm.month <= 2);
        uint64_t era = (uint64_t)(y >= 0 ? y : y - 399) / 400;
        uint64_t yoe = (uint64_t)y - era * 400;
        uint64_t mp = ((uint64_t)tm.month + 9) % 12;
        uint64_t doy = (153 * mp + 2) / 5 + tm.day - 1;
        uint64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
        int64_t days = (int64_t)(era * 146097 + doe) - 719468;
        base_sec = days * 86400 + (int64_t)tm.hour * 3600 +
                   (int64_t)tm.minute * 60 + tm.second;
        base_ticks = tm.ticks;
        anchored = 1;
    }
    uint64_t elapsed = tm.ticks - base_ticks; /* 100 Hz PIT */
    out->sec = base_sec + (int64_t)(elapsed / 100);
    out->nsec = (uint32_t)(elapsed % 100) * 10000000u;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
}
static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

/* Write protective MBR + GPT header/entries + backup GPT. */
static int write_gpt(uint64_t index, uint64_t total_sectors,
                     uint64_t root_sectors)
{
    static uint8_t entries[32 * 512];
    memset(entries, 0, sizeof(entries));
    /* Entry 0: ESP. Entry 1: TushiFS root. */
    struct {
        const uint8_t *guid;
        uint64_t first, last;
        const char *name;
    } parts[2] = {
        {GPT_TYPE_ESP, ESP_LBA, ESP_LBA + ESP_SECTORS - 1, "TUSHI ESP"},
        {GPT_TYPE_TUSHIFS, ROOT_LBA, ROOT_LBA + root_sectors - 1,
         "TUSHI ROOT"},
    };
    for (int i = 0; i < 2; i++) {
        uint8_t *e = entries + i * 128;
        memcpy(e, parts[i].guid, 16);
        /* Unique GUID: deterministic from type + index (declared;
         * uniqueness across disks is not security-relevant here). */
        memcpy(e + 16, parts[i].guid, 16);
        e[16] ^= (uint8_t)(0xA0 + i);
        put64(e + 32, parts[i].first);
        put64(e + 40, parts[i].last);
        put64(e + 48, 0);
        for (int j = 0; parts[i].name[j] && j < 36; j++) {
            e[56 + j * 2] = (uint8_t)parts[i].name[j];
            e[57 + j * 2] = 0;
        }
    }
    uint32_t entries_crc = gpt_crc32(entries, sizeof(entries));

    static uint8_t sector[512];
    /* Protective MBR. */
    memset(sector, 0, sizeof(sector));
    sector[446 + 4] = 0xEE;
    put32(sector + 446 + 8, 1);
    uint64_t pmbr = total_sectors - 1;
    put32(sector + 446 + 12, pmbr > 0xFFFFFFFFu ? 0xFFFFFFFFu
                                                : (uint32_t)pmbr);
    sector[510] = 0x55;
    sector[511] = 0xAA;
    if (disk_write(index, 0, sector, 1) != 0)
        return -1;
    /* Entries at LBA 2..33, backup entries before backup header. */
    if (disk_write(index, 2, entries, 32) != 0)
        return -1;
    uint64_t backup_entries_lba = total_sectors - 33;
    if (disk_write(index, backup_entries_lba, entries, 32) != 0)
        return -1;
    /* Headers (primary LBA1, backup last LBA). */
    for (int copy = 0; copy < 2; copy++) {
        memset(sector, 0, sizeof(sector));
        memcpy(sector, "EFI PART", 8);
        put32(sector + 8, 0x00010000); /* revision 1.0 */
        put32(sector + 12, 92);        /* header size */
        put64(sector + 24, copy == 0 ? 1 : total_sectors - 1);
        put64(sector + 32, copy == 0 ? total_sectors - 1 : 1);
        put64(sector + 40, 34); /* first usable */
        put64(sector + 48, total_sectors - 34);
        /* Disk GUID deterministic (declared, see unique GUID note). */
        memcpy(sector + 56, GPT_TYPE_TUSHIFS, 16);
        sector[56] ^= 0x5A;
        put64(sector + 72, copy == 0 ? 2 : backup_entries_lba);
        put32(sector + 80, 128); /* num entries */
        put32(sector + 84, 128); /* entry size */
        put32(sector + 88, entries_crc);
        put32(sector + 16, gpt_crc32(sector, 92));
        if (disk_write(index, copy == 0 ? 1 : total_sectors - 1,
                       sector, 1) != 0)
            return -1;
    }
    return 0;
}

static const char *const system_files[] = {
    "/bin/hello", "/bin/sh", "/bin/permtest", "/bin/desktop",
    "/bin/welcome", "/bin/demo", "/bin/explorer", "/bin/terminal",
    "/bin/text", "/bin/calculator", "/bin/taskmgr", "/bin/settings",
    "/bin/netinfo", "/bin/installer", "/bin/updater",
    "/bin/serviced",
    "/bin/linux-hello", "/bin/win-hello.exe", NULL
    /* Hostile-image fixtures (bad-elf, win-bad.exe) are NOT
     * installed (M11 F4): self-tests are gated to live/test
     * images, an installed system never needs them. */
};

/* Real Linux userspace (SWARM3 track D): the same named apps
 * the live image proves in the M6 self-test, copied so the
 * INSTALLED system is a complete system, not a native-only
 * shell. BusyBox 1.37.0 + GNU make/tar/gzip + curl 8.11.1
 * (HTTPS, mbedTLS, Mozilla CA bundle at its compiled-in
 * default path) + Lua 5.4.8 + SQLite 3.50.4 + CPython 3.12.12
 * (stdlib subset in /usr/lib/python312.zip + os.py landmark +
 * lib-dynload/.keep, exactly as live) + git 2.47.1 (builtin
 * subcommands, NO_CURL: no https transport, declared) +
 * cairo-test (cairo/pixman/fontconfig/freetype stack, DejaVu
 * Sans font + /etc/fonts/fonts.conf) are static musl;
 * *-sys are the unmodified host glibc binaries (sed/grep +
 * glibc2 ls/cat/cp/mkdir/rm/head/wc/mawk). Every file fits
 * the TushiFS per-file cap (preflight asserts it; git and
 * python3 are the largest, under 4 MiB). NOT installed, by
 * declaration: zip/unzip binaries do not exist in the live
 * userspace (BusyBox built without unzip; archive = tar+gzip,
 * python312.zip is the CPython stdlib, not a zip tool); the
 * M17 test CA cert (/etc/ssl/certs/tushi-test-ca.crt) is a
 * build-time fixture trust anchor and never ships installed;
 * test fixtures (musl-*, glibc-hello/fileio/pthread/dlopen/
 * syscall/pthread2, sqlite-test, tools-httpd, busybox/tools/
 * git/curl-https test scripts) stay live-only. /bin/sh stays
 * the native Tushi shell (session shell); BusyBox ash is
 * /bin/ash and /bin/busybox sh. */
struct payload_file { const char *path; int exec; };
static const struct payload_file linux_files[] = {
    {"/bin/busybox", 1}, {"/bin/make", 1}, {"/bin/tar", 1},
    {"/bin/gzip", 1}, {"/bin/curl", 1}, {"/bin/lua", 1},
    {"/bin/sqlite3", 1}, {"/bin/python3", 1}, {"/bin/git", 1},
    {"/bin/cairo-test", 1},
    {"/bin/sed-sys", 1}, {"/bin/grep-sys", 1},
    {"/bin/ls-sys", 1}, {"/bin/cat-sys", 1}, {"/bin/cp-sys", 1},
    {"/bin/mkdir-sys", 1}, {"/bin/rm-sys", 1},
    {"/bin/head-sys", 1}, {"/bin/wc-sys", 1},
    {"/bin/mawk-sys", 1},
    {"/usr/share/lua/selftest.lua", 0},
    {"/usr/lib/python312.zip", 0},
    {"/usr/lib/python3.12/os.py", 0},
    {"/usr/lib/python3.12/lib-dynload/.keep", 0},
    {"/usr/share/python/selftest.py", 0},
    {"/usr/share/fonts/DejaVuSans.ttf", 0},
    {"/etc/fonts/fonts.conf", 0},
    {"/etc/ssl/certs/ca-certificates.crt", 0}, {NULL, 0}
};

/* BusyBox applet links (only applets compiled into the live
 * BusyBox config fragment; each link is a real execve of
 * /bin/busybox dispatched by argv[0]). "sh" is deliberately
 * absent: /bin/sh is the native shell. */
static const char *const busybox_applets[] = {
    "ash", "echo", "ls", "cat", "mkdir", "rm", "cp", "mv",
    "grep", "egrep", "fgrep", "sed", "wc", "head", "tail",
    "printf", "test", "true", "false", "pwd", "env", "id",
    "uname", "date", "tr", "touch", "sleep", NULL
};

/* Compat runtime libraries (review: user32/dynamic loader were
 * live-only, so an installed system could not run win-gui or
 * dynamically linked Linux apps at all), plus the Linux dynamic
 * loaders/libraries sed-sys/grep-sys and any musl-dynamic app
 * need: ld-musl + libc.so (same bytes, as on live), ld-linux +
 * glibc libc and the DT_NEEDED closure of the *-sys tools
 * (pcre2 for grep, acl/selinux/attr for ls/cp/mkdir/rm, libm
 * for mawk, nss_files + locale C.utf8 for glibc2, libgcc_s).
 * Loaders/libc keep 0755 like the live image. Test
 * apps/fixtures (libglibctest.so) stay live-only. */
static const struct payload_file lib_files[] = {
    {"/lib/kernel32.dll", 0}, {"/lib/user32.dll", 0},
    {"/lib/ld-tushi.so.1", 0}, {"/lib/libtushilinux.so.1", 0},
    {"/lib/ld-musl-x86_64.so.1", 1}, {"/lib/libc.so", 1},
    {"/lib64/ld-linux-x86-64.so.2", 1},
    {"/lib/x86_64-linux-gnu/libc.so.6", 1},
    {"/lib/x86_64-linux-gnu/libpcre2-8.so.0", 0},
    {"/lib/x86_64-linux-gnu/libacl.so.1", 0},
    {"/lib/x86_64-linux-gnu/libselinux.so.1", 0},
    {"/lib/x86_64-linux-gnu/libattr.so.1", 0},
    {"/lib/x86_64-linux-gnu/libm.so.6", 0},
    {"/lib/x86_64-linux-gnu/libnss_files.so.2", 0},
    {"/lib/x86_64-linux-gnu/libgcc_s.so.1", 0},
    {"/usr/lib/locale/C.utf8/LC_ADDRESS", 0},
    {"/usr/lib/locale/C.utf8/LC_COLLATE", 0},
    {"/usr/lib/locale/C.utf8/LC_CTYPE", 0},
    {"/usr/lib/locale/C.utf8/LC_IDENTIFICATION", 0},
    {"/usr/lib/locale/C.utf8/LC_MEASUREMENT", 0},
    {"/usr/lib/locale/C.utf8/LC_MONETARY", 0},
    {"/usr/lib/locale/C.utf8/LC_NAME", 0},
    {"/usr/lib/locale/C.utf8/LC_NUMERIC", 0},
    {"/usr/lib/locale/C.utf8/LC_PAPER", 0},
    {"/usr/lib/locale/C.utf8/LC_TELEPHONE", 0},
    {"/usr/lib/locale/C.utf8/LC_TIME", 0},
    {"/usr/lib/locale/C.utf8/LC_MESSAGES/SYS_LC_MESSAGES", 0},
    {NULL, 0}
};

/* Installed-system Linux check, written to
 * /etc/installed-linux-check.sh and run after reboot from the
 * installed disk by the boot test as:
 *   run /bin/busybox sh /etc/installed-linux-check.sh
 * (uid 1000). Every named app asserts output and exit code;
 * success prints INSTALLED-LINUX-OK and exits 0, any failure
 * prints INSTALLED-LINUX-FAIL <what> and exits 1. It is a
 * shipped diagnostic, not a test fixture: it proves the
 * installed userspace on the user's own disk. curl is
 * version + CA-bundle presence here (no server on an
 * installed boot; verified HTTPS vs the local peer and the
 * loopback fetch are proven on live), ld-musl is run directly
 * (no dynamic-musl userspace app ships; static apps above).
 * CPython runs its shipped selftest (exit 54), git does a
 * real init/add/commit/log/fsck cycle, cairo-test renders
 * text through fontconfig/DejaVu to PNG (exit 55). */
static const char installed_check[] =
    "#!/bin/busybox sh\n"
    "BB=/bin/busybox\n"
    "DIR=/home/installed-check\n"
    "export HOME=/home PATH=/bin\n"
    "fail() { echo \"INSTALLED-LINUX-FAIL $1\"; "
    "cd /home 2>/dev/null; $BB rm -rf \"$DIR\" 2>/dev/null; "
    "exit 1; }\n"
    "eq() { [ \"$2\" = \"$3\" ] || "
    "fail \"$1 expected=[$2] got=[$3]\"; "
    "echo \"INSTALLED-$1-OK\"; }\n"
    "# applet links dispatch by argv[0]\n"
    "out=$(/bin/echo applet-echo) || fail echo-link-exit\n"
    "eq ECHO-LINK applet-echo \"$out\"\n"
    "out=$(/bin/uname -s) || fail uname-link-exit\n"
    "eq UNAME-LINK TushiOS \"$out\"\n"
    "out=$(/bin/id -u) || fail id-link-exit\n"
    "eq ID-LINK 1000 \"$out\"\n"
    "out=$(/bin/ls /bin) || fail ls-link-exit\n"
    "case \"$out\" in *busybox*make*tar*) "
    "echo INSTALLED-LS-LINK-OK ;; "
    "*) fail \"ls-link got=[$out]\" ;; esac\n"
    "out=$($BB sh -c 'echo inner-$((6*7))') || fail ash-exit\n"
    "eq ASH inner-42 \"$out\"\n"
    "out=$(/bin/ash -c 'echo ash-link') || fail ash-link-exit\n"
    "eq ASH-LINK ash-link \"$out\"\n"
    "cd /home || fail cd-home\n"
    "$BB rm -rf \"$DIR\" || fail rm-stale\n"
    "$BB mkdir \"$DIR\" || fail mkdir\n"
    "cd \"$DIR\" || fail cd-dir\n"
    "# /proc and /dev overlays on the installed system\n"
    "out=$($BB cat /proc/version) || fail proc-version\n"
    "case \"$out\" in *Tushi*|*tushi*|*Linux*|*0.*) "
    "echo INSTALLED-PROC-OK ;; "
    "*) fail \"proc-version got=[$out]\" ;; esac\n"
    "out=$($BB cat /dev/null; echo devnull-$?) || fail dev-null\n"
    "eq DEV-NULL devnull-0 \"$out\"\n"
    "# GNU make with ash recipes\n"
    "$BB printf '%s\\n' 'SHELL = /bin/busybox' "
    "'.SHELLFLAGS = sh -c' 'all: app.txt' 'app.txt: in.txt' "
    "> Makefile || fail makefile\n"
    "$BB printf '\\t%s\\n' "
    "'/bin/busybox cat in.txt > app.txt' >> Makefile "
    "|| fail makefile-recipe\n"
    "$BB printf 'made-on-installed\\n' > in.txt || fail make-in\n"
    "/bin/make >/dev/null || fail make-exit\n"
    "eq MAKE made-on-installed \"$($BB cat app.txt)\"\n"
    "# GNU tar + gzip roundtrip, byte-exact extract\n"
    "$BB mkdir tree || fail tar-mkdir\n"
    "$BB printf 'alpha\\nbeta\\n' > tree/a.txt || fail tar-a\n"
    "/bin/tar -cf - tree | /bin/gzip -n > arc.tgz "
    "|| fail tar-gzip-create\n"
    "/bin/gzip -t arc.tgz || fail gzip-test\n"
    "$BB mkdir out || fail tar-out-mkdir\n"
    "/bin/gzip -dc arc.tgz | /bin/tar -mxf - -C out "
    "|| fail tar-extract\n"
    "eq TAR-GZIP \"alpha\nbeta\" \"$($BB cat out/tree/a.txt)\"\n"
    "# versions of the named upstream tools\n"
    "out=$(/bin/curl --version) || fail curl-version-exit\n"
    "case \"$out\" in \"curl 8.11.1\"*\"mbedTLS/3.6.2\"*) "
    "echo INSTALLED-CURL-OK ;; "
    "*) fail \"curl-version got=[$out]\" ;; esac\n"
    "case \"$out\" in *\"Protocols: http https\"*) "
    "echo INSTALLED-CURL-HTTPS-OK ;; "
    "*) fail \"curl-protocols got=[$out]\" ;; esac\n"
    "$BB test -s /etc/ssl/certs/ca-certificates.crt "
    "|| fail ca-bundle-missing\n"
    "out=$($BB grep -c \"BEGIN CERTIFICATE\" "
    "/etc/ssl/certs/ca-certificates.crt) || fail ca-bundle-grep\n"
    "[ \"$out\" -gt 50 ] || fail \"ca-bundle-count got=$out\"\n"
    "echo INSTALLED-CA-BUNDLE-OK\n"
    "out=$(/bin/make --version) || fail make-version-exit\n"
    "case \"$out\" in \"GNU Make 4.4.1\"*) "
    "echo INSTALLED-MAKE-VERSION-OK ;; "
    "*) fail \"make-version got=[$out]\" ;; esac\n"
    "# Lua interpreter + shipped selftest (exit 51 by design)\n"
    "out=$(/bin/lua /usr/share/lua/selftest.lua); code=$?\n"
    "[ \"$code\" = 51 ] || fail \"lua-exit code=$code\"\n"
    "case \"$out\" in *LUA-APP-OK*) echo INSTALLED-LUA-OK ;; "
    "*) fail \"lua got=[$out]\" ;; esac\n"
    "# SQLite CLI: real database on the installed disk\n"
    "out=$(/bin/sqlite3 check.db "
    "\"create table t(x); insert into t values(42); "
    "select x from t;\") || fail sqlite-exit\n"
    "eq SQLITE 42 \"$out\"\n"
    "# glibc dynamic apps through installed ld-linux\n"
    "out=$(/bin/sed-sys -n 's/Tushi/GLIBC-SED-OK/p' /etc/motd) "
    "|| fail sed-sys-exit\n"
    "case \"$out\" in *GLIBC-SED-OK*) "
    "echo INSTALLED-GLIBC-SED-OK ;; "
    "*) fail \"sed-sys got=[$out]\" ;; esac\n"
    "/bin/grep-sys -q installato /etc/motd "
    "|| fail grep-sys-exit\n"
    "echo INSTALLED-GLIBC-GREP-OK\n"
    "# CPython 3.12 + stdlib zip: shipped selftest, exit 54\n"
    "out=$(/bin/python3 /usr/share/python/selftest.py); code=$?\n"
    "[ \"$code\" = 54 ] || fail \"python-exit code=$code\"\n"
    "case \"$out\" in *PYTHON-APP-OK*) "
    "echo INSTALLED-PYTHON-OK ;; "
    "*) fail \"python got=[$out]\" ;; esac\n"
    "# git: real repo cycle on the installed disk\n"
    "export GIT_CONFIG_NOSYSTEM=1 GIT_PAGER=cat PAGER=cat "
    "TERM=dumb\n"
    "out=$(/bin/git --version) || fail git-version-exit\n"
    "eq GIT-VERSION \"git version 2.47.1\" \"$out\"\n"
    "/bin/git init -q -b main --template= repo "
    "|| fail git-init\n"
    "cd repo || fail git-cd\n"
    "/bin/git config user.name \"Tushi Test\" "
    "|| fail git-config-name\n"
    "/bin/git config user.email tushi@example.invalid "
    "|| fail git-config-email\n"
    "/bin/git config gc.auto 0 || fail git-config-gc\n"
    "$BB printf 'installed git\\n' > hello.txt "
    "|| fail git-write\n"
    "/bin/git add hello.txt || fail git-add\n"
    "/bin/git commit -q -m \"installed commit\" "
    "|| fail git-commit\n"
    "eq GIT-LOG \"installed commit\" "
    "\"$(/bin/git log -1 --format=%s)\"\n"
    "out=$(/bin/git status --porcelain) || fail git-status\n"
    "eq GIT-CLEAN \"\" \"$out\"\n"
    "/bin/git fsck --strict >/dev/null 2>&1 || fail git-fsck\n"
    "echo INSTALLED-GIT-OK\n"
    "cd \"$DIR\" || fail git-cd-back\n"
    "# cairo/fontconfig/freetype + DejaVu: render+PNG, exit 55\n"
    "out=$(/bin/cairo-test); code=$?\n"
    "[ \"$code\" = 55 ] || fail \"cairo-exit code=$code\"\n"
    "case \"$out\" in *CAIRO-FONTCONFIG-OK*CAIRO-APP-OK*) "
    "echo INSTALLED-CAIRO-OK ;; "
    "*) fail \"cairo got=[$out]\" ;; esac\n"
    "$BB rm -f /home/cairo-test.png || fail cairo-cleanup\n"
    "$BB rm -rf /home/.cache || fail cairo-cache-cleanup\n"
    "# glibc2 system tools via installed ld-linux\n"
    "out=$(/bin/ls-sys /bin) || fail ls-sys-exit\n"
    "case \"$out\" in *cairo-test*git*python3*) "
    "echo INSTALLED-GLIBC-LS-OK ;; "
    "*) fail \"ls-sys got=[$out]\" ;; esac\n"
    "out=$(echo \"a b c\" | /bin/mawk-sys '{print $2}') "
    "|| fail mawk-exit\n"
    "eq GLIBC-MAWK b \"$out\"\n"
    "# touch applet link (timestamps track)\n"
    "/bin/touch touched.txt || fail touch-exit\n"
    "$BB test -f touched.txt || fail touch-missing\n"
    "echo INSTALLED-TOUCH-OK\n"
    "# ld-musl present and executable (direct run: banner, "
    "exit 1)\n"
    "out=$(/lib/ld-musl-x86_64.so.1 2>&1); code=$?\n"
    "[ \"$code\" = 1 ] || fail \"ld-musl-exit code=$code\"\n"
    "case \"$out\" in *\"musl libc\"*) "
    "echo INSTALLED-LD-MUSL-OK ;; "
    "*) fail \"ld-musl got=[$out]\" ;; esac\n"
    "cd /home || fail cd-back\n"
    "$BB rm -rf \"$DIR\" || fail rm-rf\n"
    "echo INSTALLED-LINUX-OK\n"
    "exit 0\n";

static int copy_to_tushifs(tushifs_t *fs, const char *path, int exec)
{
    uint64_t len = 0;
    uint8_t *data = read_whole_file(path, &len);
    if (!data) {
        printf("installer: cannot read %s\n", path);
        return -1;
    }
    printf("installer: copy %s (%llu bytes)\n", path,
           (unsigned long long)len);
    int rc = tushifs_create(fs, path, 0);
    uint64_t wrote = 0;
    if (rc == 0)
        rc = tushifs_write(fs, path, 0, data, len, &wrote);
    if (rc == 0 && wrote != len)
        rc = -1;
    if (rc == 0 && exec)
        rc = tushifs_chmod(fs, path, 0755);
    free(data);
    if (rc != 0)
        printf("installer: cannot write %s rc=%d\n", path, rc);
    return rc;
}

static int write_text(tushifs_t *fs, const char *path, const char *text)
{
    uint64_t len = strlen(text);
    if (tushifs_create(fs, path, 0) != 0)
        return -1;
    uint64_t wrote = 0;
    if (tushifs_write(fs, path, 0, text, len, &wrote) != 0 ||
        wrote != len)
        return -1;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 3 || strcmp(argv[2], "--yes") != 0) {
        printf("usage: installer <disk-index> --yes [username]\n"
               "WARNING: erases the target disk completely.\n");
        return 1;
    }
    uint64_t index = (uint64_t)(argv[1][0] - '0');
    if (argv[1][1] != 0 || argv[1][0] < '0' || argv[1][0] > '9')
        return fail("bad disk index");
    const char *username = argc > 3 ? argv[3] : "tushi";
    /* Username validation (review M9/M10: unbounded username was a
     * stack smash + path/config injection). ^[a-z][a-z0-9_-]{0,31}$ */
    {
        uint64_t ul = strlen(username);
        int ok = ul >= 1 && ul <= 32 &&
                 username[0] >= 'a' && username[0] <= 'z';
        for (uint64_t i = 1; ok && i < ul; i++) {
            char c = username[i];
            ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                 c == '_' || c == '-';
        }
        if (!ok)
            return fail("bad username (a-z, 0-9, _-, max 32)");
    }
    /* Test update packages are NOT copied by default; only with
     * this explicit flag, used by the boot test. No private or
     * symmetric key ever ships: verification uses the embedded
     * public key (M11). */
    int with_fixtures = argc > 4 &&
        strcmp(argv[4], "--with-test-update-fixtures") == 0;
    if (getuid() != 0)
        return fail("must run as root");
    tushi_disk_info_t info;
    if (disk_info(index, &info) != 0)
        return fail("no such disk");
    if (info.is_root)
        return fail("refusing to install over the mounted root disk");
    if (info.sectors < ROOT_LBA + 65536)
        return fail("target disk too small (need >= 72 MiB, "
                    "full userspace needs more: see payload)");
    uint64_t root_sectors = info.sectors - ROOT_LBA - 34;
    if (root_sectors > 240u * 2048u)
        root_sectors = 240u * 2048u; /* TushiFS v1 size cap */
    printf("installer: target disk %llu (%llu MiB), user %s\n",
           (unsigned long long)index,
           (unsigned long long)(info.sectors / 2048), username);

    /* Preflight: EVERYTHING must exist before we erase anything
     * (review M9/M10: missing system file used to surface after
     * GPT/ESP/root format, leaving a half-install). */
    uint64_t efi_len = 0, kern_len = 0, ksig_len = 0;
    uint8_t *efi = read_whole_file("/install/BOOTX64.EFI", &efi_len);
    uint8_t *kern = read_whole_file("/install/KERNEL.ELF", &kern_len);
    uint8_t *ksig = read_whole_file("/install/KERNEL.SIG", &ksig_len);
    if (!efi || !kern || !ksig || ksig_len != 64)
        return fail("missing /install payloads on live system");
    /* Payload accounting (SWARM3 track D): every file that will
     * be copied is stat'ed and summed BEFORE anything is
     * erased; a file over the TushiFS per-file cap or a payload
     * that cannot fit the root partition (with filesystem
     * overhead + working slack) refuses the install up front
     * instead of failing half-written. Root is capped at
     * 240 MiB by TushiFS v1 geometry above, so a bigger disk
     * does not grow the installed root (declared). */
    uint64_t payload_bytes = efi_len + kern_len;
    for (int i = 0; system_files[i]; i++) {
        tushi_stat_t st;
        if (stat(system_files[i], &st) != 0 || st.is_dir) {
            printf("installer: preflight missing %s\n", system_files[i]);
            return fail("preflight: system file missing");
        }
        if (st.size > TUSHIFS_MAX_FILE)
            return fail("preflight: system file over TushiFS cap");
        payload_bytes += st.size;
    }
    const struct payload_file *payloads[2] = {linux_files, lib_files};
    for (int k = 0; k < 2; k++)
        for (int i = 0; payloads[k][i].path; i++) {
            tushi_stat_t st;
            if (stat(payloads[k][i].path, &st) != 0 || st.is_dir) {
                printf("installer: preflight missing %s\n",
                       payloads[k][i].path);
                return fail("preflight: linux userspace missing");
            }
            if (st.size > TUSHIFS_MAX_FILE)
                return fail("preflight: file over TushiFS cap");
            payload_bytes += st.size;
        }
    payload_bytes += strlen(installed_check) + 65536;
    uint64_t root_bytes = root_sectors * 512u;
    /* Inode table/bitmap/directories + 8 MiB working slack for
     * the installed user (databases, archives, updates). */
    if (payload_bytes + 8u * 1024 * 1024 > root_bytes) {
        printf("installer: payload %llu MiB does not fit root "
               "%llu MiB\n",
               (unsigned long long)(payload_bytes >> 20),
               (unsigned long long)(root_bytes >> 20));
        return fail("target disk too small for full userspace");
    }
    printf("installer: payload %llu MiB, root %llu MiB\n",
           (unsigned long long)(payload_bytes >> 20),
           (unsigned long long)(root_bytes >> 20));

    if (write_gpt(index, info.sectors, root_sectors) != 0)
        return fail("gpt write");

    /* ESP FAT32 + bootloader/kernel slot A + config. */
    static disk_shim_ctx_t esp_ctx;
    static blockdev_t esp_dev;
    shim_init(&esp_dev, &esp_ctx, index, 0, info.sectors);
    if (fat32_format(&esp_dev, ESP_LBA, ESP_SECTORS, "TUSHI ESP") != 0)
        return fail("esp format");
    static fat32_t esp;
    if (fat32_mount(&esp, &esp_dev, ESP_LBA) != 0)
        return fail("esp mount");
    if (fat32_write_file(&esp, "/EFI/BOOT/BOOTX64.EFI", efi,
                         efi_len) != 0)
        return fail("esp bootloader write");
    if (fat32_write_file(&esp, "/KERNEL.ELF", kern, kern_len) != 0)
        return fail("esp kernel write");
    if (fat32_write_file(&esp, "/KERNEL.SIG", ksig, ksig_len) != 0)
        return fail("esp kernel sig write");
    const char *cfg = "slot=a\n";
    if (fat32_write_file(&esp, "/TUSHI.CFG", (const uint8_t *)cfg,
                         strlen(cfg)) != 0)
        return fail("esp cfg write");
    free(efi);
    free(kern);
    free(ksig);
    printf("installer: ESP written\n");

    /* TushiFS root. */
    static disk_shim_ctx_t root_ctx;
    static blockdev_t root_dev;
    shim_init(&root_dev, &root_ctx, index, ROOT_LBA, root_sectors);
    if (tushifs_format(&root_dev) != 0)
        return fail("root format");
    static tushifs_t fs;
    if (tushifs_mount(&fs, &root_dev) != 0)
        return fail("root mount");
    tushifs_set_clock(&fs, installer_clock, NULL);
    /* FHS skeleton (M14), same as mkimage/kernel seed. */
    const char *dirs[] = {"/bin", "/usr", "/usr/bin", "/usr/lib",
                          "/usr/lib/python3.12",
                          "/usr/lib/python3.12/lib-dynload",
                          "/usr/lib/locale",
                          "/usr/lib/locale/C.utf8",
                          "/usr/lib/locale/C.utf8/LC_MESSAGES",
                          "/usr/share", "/usr/share/lua",
                          "/usr/share/python", "/usr/share/fonts",
                          "/lib", "/lib64",
                          "/lib/x86_64-linux-gnu", "/etc",
                          "/etc/fonts", "/etc/ssl",
                          "/etc/ssl/certs", "/tmp",
                          "/var", "/var/tmp", "/dev", "/proc",
                          "/run", "/run/user", "/root",
                          "/home", "/update", NULL};
    for (int i = 0; dirs[i]; i++)
        if (tushifs_create(&fs, dirs[i], 1) != 0)
            return fail("mkdir");
    if (tushifs_chmod(&fs, "/tmp", 01777) != 0 ||
        tushifs_chmod(&fs, "/var/tmp", 01777) != 0 ||
        tushifs_chmod(&fs, "/root", 0700) != 0)
        return fail("chmod tmp/root");
    if (tushifs_symlink(&fs, "/etc/mtab", "/proc/mounts", 0,
                        0) != 0 ||
        tushifs_symlink(&fs, "/usr/bin/sh", "../../bin/sh", 0,
                        0) != 0 ||
        tushifs_symlink(&fs, "/usr/lib/libc.so",
                        "../../lib/libc.so", 0, 0) != 0)
        return fail("FHS symlinks");
    for (int i = 0; system_files[i]; i++)
        if (copy_to_tushifs(&fs, system_files[i], 1) != 0)
            return fail("system copy");
    for (int i = 0; linux_files[i].path; i++)
        if (copy_to_tushifs(&fs, linux_files[i].path,
                            linux_files[i].exec) != 0)
            return fail("linux userspace copy");
    for (int i = 0; lib_files[i].path; i++)
        if (copy_to_tushifs(&fs, lib_files[i].path,
                            lib_files[i].exec) != 0)
            return fail("library copy");
    /* BusyBox applet links -> busybox (relative, same dir). */
    for (int i = 0; busybox_applets[i]; i++) {
        char link[64];
        strcpy(link, "/bin/");
        strcat(link, busybox_applets[i]);
        if (tushifs_symlink(&fs, link, "busybox", 0, 0) != 0)
            return fail("busybox applet symlink");
    }
    if (write_text(&fs, "/etc/installed-linux-check.sh",
                   installed_check) != 0 ||
        tushifs_chmod(&fs, "/etc/installed-linux-check.sh",
                      0755) != 0)
        return fail("installed check write");
    printf("installer: linux userspace installed "
           "(busybox+applets, make/tar/gzip/curl-https+CA, lua, "
           "sqlite3, python3+zip, git, cairo/font, glibc tools, "
           "ld-musl, ld-linux)\n");
    /* Initial user + config. */
    char home[64];
    strcpy(home, "/home/");
    strncpy(home + 6, username, sizeof(home) - 7);
    if (tushifs_create(&fs, home, 1) != 0)
        return fail("home mkdir");
    /* /home + user home belong to uid/gid 1000 (M11 multiuser);
     * everything else stays root-owned. */
    tushifs_chown(&fs, "/home", 1000, 1000);
    tushifs_chown(&fs, home, 1000, 1000);
    /* /update belongs to the user so they can deposit a package;
     * authenticity comes from the Ed25519 signature, not from
     * who could write the file (review). */
    tushifs_chown(&fs, "/update", 1000, 1000);
    char path[96];
    strcpy(path, home);
    strcat(path, "/welcome.txt");
    if (write_text(&fs, path,
                   "Benvenuto in Tushi OS NEXT.\n"
                   "Sistema installato su disco virtuale.\n") != 0)
        return fail("welcome write");
    char userconf[128];
    strcpy(userconf, "user=");
    strcat(userconf, username);
    strcat(userconf, "\nversion=0.1.0-rc1\n");
    if (write_text(&fs, "/etc/user.conf", userconf) != 0)
        return fail("user.conf write");
    tushifs_chown(&fs, path, 1000, 1000);
    if (write_text(&fs, "/home/note.txt",
                   "Appunti di Tushi\n\n"
                   "Benvenuto in Tushi Text.\n"
                   "Scrivi qui e salva con Ctrl+S.\n") != 0)
        return fail("note write");
    if (write_text(&fs, "/home/readme.txt",
                   "Tushi OS NEXT - cartella home\n"
                   "Explorer naviga il vero TushiFS.\n"
                   "Text salva su disco, Terminal esegue comandi veri.\n") != 0)
        return fail("readme write");
    tushifs_chown(&fs, "/home/note.txt", 1000, 1000);
    tushifs_chown(&fs, "/home/readme.txt", 1000, 1000);
    if (write_text(&fs, "/etc/motd",
                   "Tushi OS NEXT 0.1.0-rc1 - sistema installato\n") != 0)
        return fail("motd write");
    /* Honest accounts (M14): root + the installed user. */
    {
        char passwd[192];
        strcpy(passwd, "root:x:0:0:root:/root:/bin/sh\n");
        strcat(passwd, username);
        strcat(passwd, ":x:1000:1000:");
        strcat(passwd, username);
        strcat(passwd, ":/home/");
        strcat(passwd, username);
        strcat(passwd, ":/bin/sh\n");
        if (write_text(&fs, "/etc/passwd", passwd) != 0)
            return fail("passwd write");
        char group[96];
        strcpy(group, "root:x:0:\n");
        strcat(group, username);
        strcat(group, ":x:1000:\n");
        if (write_text(&fs, "/etc/group", group) != 0)
            return fail("group write");
        if (write_text(&fs, "/etc/resolv.conf",
                       "# Tushi OS NEXT: no DNS server "
                       "configured\n") != 0)
            return fail("resolv.conf write");
    }
    /* Desktop config from live system when present. */
    if (copy_to_tushifs(&fs, "/home/desktop.conf", 0) != 0)
        printf("installer: no desktop.conf on live system, skipped\n");
    else
        tushifs_chown(&fs, "/home/desktop.conf", 1000, 1000);
    if (with_fixtures) {
        (void)copy_to_tushifs(&fs, "/update/pkg.tupd", 0);
        (void)copy_to_tushifs(&fs, "/update/pkg3.tupd", 0);
        (void)copy_to_tushifs(&fs, "/update/corrupt.tupd", 0);
        (void)copy_to_tushifs(&fs, "/update/wrongkey.tupd", 0);
        (void)copy_to_tushifs(&fs, "/update/legacy.tupd", 0);
        printf("installer: test update fixtures copied (explicit flag)\n");
    }
    printf("INSTALL-OK disk=%llu user=%s\n",
           (unsigned long long)index, username);
    return 0;
}
