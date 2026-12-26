/* M6 self-tests: first real Linux and Windows applications.
 * linux-hello is a static nostdlib ELF speaking raw Linux
 * syscalls; win-hello is a PE32+ console app importing our
 * kernel32.dll. Both are loaded from TushiFS by the normal exec
 * path and must exit with their documented codes. A second
 * win-hello run at a forced non-preferred base proves PE
 * relocations. Returns milestone level reached. */
#include <stddef.h>
#include "kernel.h"
#include "sched.h"
#include "process.h"
#include "log.h"
#include "serial.h"
#include "vfs.h"
#include "tushifs.h"
#include "tushi/syscall.h"

static int spawn_wait_caps(const char *path, const char *argv0,
                           const char *argv1, uint32_t caps,
                           int *code_out)
{
    const char *argv[] = {argv0, argv1};
    spawn_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.path = path;
    opts.argc = argv1 ? 2 : 1;
    opts.argv = argv;
    opts.uid = 1000;
    opts.gid = 1000;
    opts.caps = caps;
    opts.parent_pid = task_current()->id;
    int pid = process_spawn(&opts);
    if (pid < 0)
        return pid;
    if (task_wait(pid, code_out) != 0)
        return -TUSHI_ESRCH;
    return 0;
}

static int spawn_wait(const char *path, const char *argv0,
                      uint64_t force_base, int *code_out)
{
    const char *argv[] = {argv0};
    spawn_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.path = path;
    opts.argc = 1;
    opts.argv = argv;
    opts.uid = 1000;
    opts.gid = 1000;
    opts.parent_pid = task_current()->id;
    opts.force_base = force_base;
    int pid = process_spawn(&opts);
    if (pid < 0)
        return pid;
    if (task_wait(pid, code_out) != 0)
        return -TUSHI_ESRCH;
    return 0;
}

/* Spawn with a full argv (BusyBox applet dispatch, sh script,
 * unmodified system sed/grep glibc stretch apps). */
static int spawn_argv(const char *path, const char *const *argv,
                      int argc, int *code_out)
{
    spawn_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.path = path;
    opts.argc = argc;
    opts.argv = argv;
    opts.uid = 1000;
    opts.gid = 1000;
    opts.parent_pid = task_current()->id;
    int pid = process_spawn(&opts);
    if (pid < 0)
        return pid;
    if (task_wait(pid, code_out) != 0)
        return -TUSHI_ESRCH;
    return 0;
}

int m6_selftest(int level)
{
    if (level < 5) {
        serial_puts("M6-SKIP-NOFILES\n");
        return level;
    }
    tushi_stat_t st;
    if (vfs_stat_kernel("/bin/linux-hello", &st) != 0 ||
        vfs_stat_kernel("/bin/win-hello.exe", &st) != 0 ||
        vfs_stat_kernel("/lib/kernel32.dll", &st) != 0) {
        serial_puts("M6-SKIP-NOFILES\n");
        return level;
    }

    uint64_t frames_before = frames_free_count();
    int code = -1;
    if (spawn_wait("/bin/linux-hello", "linux-hello", 0, &code) != 0 ||
        code != 7) {
        klog(LOG_ERROR, "m6", "linux-hello failed code=%d",
             (int64_t)code);
        serial_puts("M6-SELFTEST-FAIL\n");
        return level;
    }
    /* LINUX-APP-OK printed by the app itself. */

    if (spawn_wait("/bin/win-hello.exe", "win-hello", 0, &code) != 0 ||
        code != 9) {
        klog(LOG_ERROR, "m6", "win-hello failed code=%d",
             (int64_t)code);
        serial_puts("M6-SELFTEST-FAIL\n");
        return level;
    }
    /* WINDOWS-APP-OK printed by the app itself. */

    /* Same PE at a non-preferred base: DIR64 relocations must
     * make it run identically. */
    if (spawn_wait("/bin/win-hello.exe", "win-hello",
                   0x150000000ULL, &code) != 0 || code != 9) {
        klog(LOG_ERROR, "m6", "win-hello reloc failed code=%d",
             (int64_t)code);
        serial_puts("M6-SELFTEST-FAIL\n");
        return level;
    }
    serial_puts("PE-RELOC-OK\n");
    task_sleep(2);
    klog(LOG_INFO, "m6", "frames after PE-RELOC-OK: %u",
         frames_free_count());

    /* M11 fase 5: pipes/signals/fork/clone+futex app. */
    if (spawn_wait("/bin/linux-posix", "linux-posix", 0, &code) != 0 ||
        code != 11) {
        klog(LOG_ERROR, "m6", "linux-posix failed code=%d",
             (int64_t)code);
        serial_puts("M6-SELFTEST-FAIL\n");
        return level;
    }
    serial_puts("COMPAT-LINUX-POSIX-OK\n");
    task_sleep(2);
    klog(LOG_INFO, "m6", "frames after COMPAT-LINUX-POSIX-OK: %u",
         frames_free_count());

    /* Dynamic ELF through our ld-tushi + libtushilinux. */
    if (spawn_wait("/bin/linux-dynamic", "linux-dynamic", 0,
                   &code) != 0 || code != 12) {
        klog(LOG_ERROR, "m6", "linux-dynamic failed code=%d",
             (int64_t)code);
        serial_puts("M6-SELFTEST-FAIL\n");
        return level;
    }
    serial_puts("COMPAT-LINUX-DYNAMIC-OK\n");

    /* M12 Linux Foundation app: execve/cwd/dirfd/fs/mem/signals/
     * threads, exit 13. */
    if (spawn_wait("/bin/linux-m12", "linux-m12", 0, &code) != 0 ||
        code != 13) {
        klog(LOG_ERROR, "m6", "linux-m12 failed code=%d",
             (int64_t)code);
        serial_puts("M6-SELFTEST-FAIL\n");
        return level;
    }
    serial_puts("COMPAT-LINUX-M12-OK\n");

    /* Review M1: spawn linux-m12 with uid 1000 + ALL caps; its
     * caps-exec mode execs native permtest, which only passes
     * if exec cleared the caps (caps==0, disk/fb/net denied). */
    if (spawn_wait_caps("/bin/linux-m12", "linux-m12", "caps-exec",
                        TUSHI_CAP_ALL, &code) != 0 || code != 0) {
        klog(LOG_ERROR, "m6", "caps-exec failed code=%d",
             (int64_t)code);
        serial_puts("M6-SELFTEST-FAIL\n");
        return level;
    }
    serial_puts("COMPAT-LINUX-CAPS-EXEC-OK\n");
    task_sleep(2);
    klog(LOG_INFO, "m6", "frames after COMPAT-LINUX-DYNAMIC-OK: %u",
         frames_free_count());

    /* M13 musl runtime: real musl apps, static then dynamic
     * through the real ld-musl. Each named app asserts its own
     * checks and exits with its documented code. */
    {
        static const struct { const char *path; int code; }
        musl_static[] = {
            {"/bin/musl-hello", 31},
            {"/bin/musl-fileio", 32},
            {"/bin/musl-stress", 33},
            {"/bin/musl-time-signal", 34},
            {"/bin/musl-proc", 35},
            {"/bin/musl-pthread", 36},
            {"/bin/musl-syscall", 37},
            {"/bin/musl-review", 38},
            {"/bin/musl-epoll", 48},
            {"/bin/musl-unix", 49},
            {"/bin/musl-inet", 50},
            {"/bin/musl-hardening", 56},
        };
        for (unsigned i = 0;
             i < sizeof(musl_static) / sizeof(musl_static[0]);
             i++) {
            if (spawn_wait(musl_static[i].path,
                           musl_static[i].path + 5, 0,
                           &code) != 0 ||
                code != musl_static[i].code) {
                klog(LOG_ERROR, "m6", "%s failed code=%d",
                     musl_static[i].path, (int64_t)code);
                serial_puts("M6-SELFTEST-FAIL\n");
                return level;
            }
        }
    }
    serial_puts("COMPAT-MUSL-STATIC-OK\n");
    {
        static const struct { const char *path; int code; }
        musl_dyn[] = {
            {"/bin/musl-dyn-hello", 41},
            {"/bin/musl-dyn-lib", 42},
            {"/bin/musl-dlopen", 43},
            {"/bin/musl-dyn-tls", 44},
            {"/bin/musl-static-pie", 45},
            /* Interp with load_min != 0: AT_BASE == bias (M4). */
            {"/bin/musl-dyn-loadmin", 47},
        };
        for (unsigned i = 0;
             i < sizeof(musl_dyn) / sizeof(musl_dyn[0]); i++) {
            if (spawn_wait(musl_dyn[i].path,
                           musl_dyn[i].path + 5, 0, &code) != 0 ||
                code != musl_dyn[i].code) {
                klog(LOG_ERROR, "m6", "%s failed code=%d",
                     musl_dyn[i].path, (int64_t)code);
                serial_puts("M6-SELFTEST-FAIL\n");
                return level;
            }
        }
    }
    serial_puts("COMPAT-MUSL-DYNAMIC-OK\n");
    /* Negative PT_INTERP: foreign (missing) ENOENT, malformed
     * ENOEXEC, non-executable EACCES, relative ENOEXEC. */
    {
        static const struct { const char *path; int err; }
        badinterp[] = {
            {"/bin/musl-badinterp-foreign", -TUSHI_ENOENT},
            {"/bin/musl-badinterp-malformed", -TUSHI_ENOEXEC},
            {"/bin/musl-badinterp-nonexec", -TUSHI_EACCES},
            {"/bin/musl-badinterp-relative", -TUSHI_ENOEXEC},
            {"/bin/musl-badinterp-etexec", -TUSHI_ENOEXEC},
            {"/bin/musl-badinterp-selfinterp", -TUSHI_ENOEXEC},
        };
        for (unsigned i = 0;
             i < sizeof(badinterp) / sizeof(badinterp[0]); i++) {
            int rc = spawn_wait(badinterp[i].path,
                                badinterp[i].path + 5, 0, &code);
            if (rc != badinterp[i].err) {
                klog(LOG_ERROR, "m6",
                     "%s spawn rc=%d expected %d",
                     badinterp[i].path, (int64_t)rc,
                     (int64_t)badinterp[i].err);
                serial_puts("M6-SELFTEST-FAIL\n");
                return level;
            }
        }
    }
    serial_puts("COMPAT-MUSL-INTERP-NEG-OK\n");
    /* M14 userspace: plant a root-owned file in sticky /tmp
     * (the app, uid 1000, must fail to unlink/rename over it),
     * then run musl-userspace from /usr/bin with an argument
     * its /proc/self/cmdline check verifies. */
    {
        tushifs_t *fs = vfs_root_fs();
        if (fs) {
            vfs_lock();
            tushifs_stat_t rst;
            if (tushifs_stat(fs, "/tmp/rootfile", &rst) != 0 &&
                tushifs_create(fs, "/tmp/rootfile", 0) == 0) {
                uint64_t wrote = 0;
                (void)tushifs_write(fs, "/tmp/rootfile", 0,
                                    "root", 4, &wrote);
                (void)tushifs_chmod(fs, "/tmp/rootfile", 0644);
            }
            /* musl-timestamps: root-owned world-writable file
             * (utimensat now = write perm, explicit = EPERM). */
            if (tushifs_stat(fs, "/tmp/rootwrite", &rst) != 0 &&
                tushifs_create(fs, "/tmp/rootwrite", 0) == 0)
                (void)tushifs_chmod(fs, "/tmp/rootwrite", 0666);
            vfs_unlock();
        }
    }
    if (spawn_wait_caps("/usr/bin/musl-userspace",
                        "musl-userspace", "m14arg", 0,
                        &code) != 0 || code != 46) {
        klog(LOG_ERROR, "m6", "musl-userspace failed code=%d",
             (int64_t)code);
        serial_puts("M6-SELFTEST-FAIL\n");
        return level;
    }
    serial_puts("COMPAT-MUSL-USERSPACE-OK\n");
    task_sleep(2);

    /* Real TushiFS timestamps: utimensat/futimens/utimes,
     * UTIME_NOW/OMIT, permission rules, stat/statx times,
     * relatime, exit 55. */
    if (spawn_wait("/bin/musl-timestamps", "musl-timestamps", 0,
                   &code) != 0 || code != 55) {
        klog(LOG_ERROR, "m6", "musl-timestamps failed code=%d",
             (int64_t)code);
        serial_puts("M6-SELFTEST-FAIL\n");
        return level;
    }
    serial_puts("COMPAT-MUSL-TIMESTAMPS-OK\n");
    task_sleep(2);

    /* M16 processi: job control/groups/session/tty/shm app,
     * exit 54. Runs after userspace so the tty foreground
     * claim starts unclaimed; the app restores it. */
    if (spawn_wait("/bin/musl-jobctl", "musl-jobctl", 0,
                   &code) != 0 || code != 54) {
        klog(LOG_ERROR, "m6", "musl-jobctl failed code=%d",
             (int64_t)code);
        serial_puts("M6-SELFTEST-FAIL\n");
        return level;
    }
    serial_puts("COMPAT-MUSL-JOBCTL-OK\n");
    task_sleep(2);

    /* Swarm track E: big third-party musl apps. Real Lua
     * 5.4.8 interpreter runs /usr/share/lua/selftest.lua
     * (exit 51), real SQLite 3.50.4 CLI prints --version
     * (exit 0), amalgamation test creates/uses a database
     * on TushiFS (exit 52; SQLITE-PERSIST-OK on later boots
     * of the same disk). Sources pinned+fetched by
     * tests/linux-compat/apps/fetch.sh. */
    if (spawn_wait_caps("/bin/lua", "lua",
                        "/usr/share/lua/selftest.lua", 0,
                        &code) != 0 || code != 51) {
        klog(LOG_ERROR, "m6", "lua failed code=%d",
             (int64_t)code);
        serial_puts("M6-SELFTEST-FAIL\n");
        return level;
    }
    if (spawn_wait_caps("/bin/sqlite3", "sqlite3", "--version",
                        0, &code) != 0 || code != 0) {
        klog(LOG_ERROR, "m6", "sqlite3 cli failed code=%d",
             (int64_t)code);
        serial_puts("M6-SELFTEST-FAIL\n");
        return level;
    }
    if (spawn_wait("/bin/sqlite-test", "sqlite-test", 0,
                   &code) != 0 || code != 52) {
        klog(LOG_ERROR, "m6", "sqlite-test failed code=%d",
             (int64_t)code);
        serial_puts("M6-SELFTEST-FAIL\n");
        return level;
    }
    serial_puts("COMPAT-APPS-OK\n");
    /* BusyBox 1.37.0 (real upstream, static musl): argv[0]
     * applet dispatch, then the applet proof script (each
     * applet a real execve, output/exit asserted in-script,
     * exit 48 = all pass). See docs/LINUX_APPLICATION_MATRIX.md. */
    {
        const char *echo_argv[] = {"echo", "BUSYBOX-ARGV0-OK"};
        if (spawn_argv("/bin/busybox", echo_argv, 2, &code) != 0 ||
            code != 0) {
            klog(LOG_ERROR, "m6", "busybox argv0 failed code=%d",
                 (int64_t)code);
            serial_puts("M6-SELFTEST-FAIL\n");
            return level;
        }
        const char *sh_argv[] = {"busybox", "sh",
                                 "/etc/busybox-test.sh"};
        if (spawn_argv("/bin/busybox", sh_argv, 3, &code) != 0 ||
            code != 48) {
            klog(LOG_ERROR, "m6", "busybox script failed code=%d",
                 (int64_t)code);
            serial_puts("M6-SELFTEST-FAIL\n");
            return level;
        }
    }
    serial_puts("COMPAT-BUSYBOX-OK\n");
    task_sleep(2);

    /* SWARM2 track D: real upstream tools (static musl):
     * GNU make 4.4.1 builds a real Makefile with BusyBox ash
     * recipes, GNU tar 1.35 + gzip 1.13 create/list/extract
     * with byte-exact diff, curl 8.11.1 + mbedTLS 3.6.2
     * fetches HTTP from the loopback one-shot server
     * (verified HTTPS: curl-https-test.sh, M17 scenario).
     * Script
     * asserts output/exit per tool, exit 54 = all pass. See
     * tests/linux-compat/tools/ + docs/LINUX_APPLICATION_MATRIX.md. */
    {
        const char *sh_argv[] = {"busybox", "sh",
                                 "/etc/tools-test.sh"};
        if (spawn_argv("/bin/busybox", sh_argv, 3, &code) != 0 ||
            code != 54) {
            klog(LOG_ERROR, "m6", "tools script failed code=%d",
                 (int64_t)code);
            serial_puts("M6-SELFTEST-FAIL\n");
            return level;
        }
    }
    serial_puts("COMPAT-TOOLS-OK\n");
    klog(LOG_INFO, "m6", "frames after COMPAT-TOOLS-OK: %u",
         frames_free_count());
    /* SWARM2 track C: real CPython 3.12.12, musl static,
     * essential modules built in (no dlopen), stdlib subset
     * in /usr/lib/python312.zip. Runs the committed script
     * (core/json/re/os-io/math/hashlib/subprocess busybox
     * echo), exit 54. See tests/linux-compat/python/. */
    if (spawn_wait_caps("/bin/python3", "python3",
                        "/usr/share/python/selftest.py", 0,
                        &code) != 0 || code != 54) {
        klog(LOG_ERROR, "m6", "python3 failed code=%d",
             (int64_t)code);
        serial_puts("M6-SELFTEST-FAIL\n");
        return level;
    }
    serial_puts("COMPAT-PYTHON-OK\n");
    task_sleep(2);

    /* SWARM3 track B: real upstream git 2.47.1 + zlib 1.3.1
     * (static musl, single binary, builtin subcommands only,
     * NO_CURL/NO_EXPAT/NO_OPENSSL declared): init/config/
     * add/commit/log/status-clean/diff/branch/checkout/
     * merge/fsck on a real TushiFS repository, https clone
     * honestly refused. Script asserts output/exit per step,
     * exit 55 = all pass. See tests/linux-compat/git/ +
     * docs/LINUX_APPLICATION_MATRIX.md. */
    {
        const char *sh_argv[] = {"busybox", "sh",
                                 "/etc/git-test.sh"};
        if (spawn_argv("/bin/busybox", sh_argv, 3, &code) != 0 ||
            code != 55) {
            klog(LOG_ERROR, "m6", "git script failed code=%d",
                 (int64_t)code);
            serial_puts("M6-SELFTEST-FAIL\n");
            return level;
        }
    }
    serial_puts("COMPAT-GIT-OK\n");
    task_sleep(2);

    /* SWARM3 track C: cairo/fontconfig stack (static musl):
     * real cairo 1.16.0 image surface + pixman, fontconfig
     * 2.15.0 matching DejaVu Sans in /usr/share/fonts via
     * /etc/fonts/fonts.conf, freetype text, PNG written to
     * TushiFS and re-opened, pixels/dimensions/deterministic
     * hash asserted in-app, exit 55 = all pass. See
     * tests/linux-compat/cairo/ + docs/LINUX_APPLICATION_MATRIX.md.
     * GTK itself NOT TESTED (this is its graphics/font stack). */
    if (spawn_wait("/bin/cairo-test", "cairo-test", 0,
                   &code) != 0 || code != 55) {
        klog(LOG_ERROR, "m6", "cairo-test failed code=%d",
             (int64_t)code);
        serial_puts("M6-SELFTEST-FAIL\n");
        return level;
    }
    serial_puts("COMPAT-CAIRO-OK\n");
    klog(LOG_INFO, "m6", "frames after COMPAT-CAIRO-OK: %u",
         frames_free_count());
    task_sleep(2);

    /* SWARM track C: real glibc dynamic apps through the real
     * ld-linux (/lib64/ld-linux-x86-64.so.2 + libc.so.6 from
     * the host, build-time copies), then the unmodified system
     * sed/grep stretch. Named apps only, exit codes asserted. */
    {
        static const struct { const char *path; int code; }
        glibc_apps[] = {
            {"/bin/glibc-hello", 51},
            {"/bin/glibc-fileio", 52},
            {"/bin/glibc-pthread", 53},
            /* SWARM2 track E: dlopen/NSS, statfs/sendfile/
             * sigaltstack/locale, advanced pthread. */
            {"/bin/glibc-dlopen", 54},
            {"/bin/glibc-syscall", 55},
            {"/bin/glibc-pthread2", 56},
        };
        for (unsigned i = 0;
             i < sizeof(glibc_apps) / sizeof(glibc_apps[0]); i++) {
            if (spawn_wait(glibc_apps[i].path,
                           glibc_apps[i].path + 5, 0,
                           &code) != 0 ||
                code != glibc_apps[i].code) {
                klog(LOG_ERROR, "m6", "%s failed code=%d",
                     glibc_apps[i].path, (int64_t)code);
                serial_puts("M6-SELFTEST-FAIL\n");
                return level;
            }
        }
    }
    serial_puts("COMPAT-GLIBC-OK\n");
    {
        static const char *const sed_argv[] = {
            "sed", "-n", "s/Tushi/GLIBC-SED-OK/p", "/etc/motd",
        };
        if (spawn_argv("/bin/sed-sys", sed_argv, 4,
                            &code) != 0 || code != 0) {
            klog(LOG_ERROR, "m6", "sed-sys failed code=%d",
                 (int64_t)code);
            serial_puts("M6-SELFTEST-FAIL\n");
            return level;
        }
        static const char *const grep_argv[] = {
            "grep", "Benvenuto", "/etc/motd",
        };
        if (spawn_argv("/bin/grep-sys", grep_argv, 3,
                            &code) != 0 || code != 0) {
            klog(LOG_ERROR, "m6", "grep-sys failed code=%d",
                 (int64_t)code);
            serial_puts("M6-SELFTEST-FAIL\n");
            return level;
        }
    }
    serial_puts("COMPAT-GLIBC-SYS-OK\n");
    /* SWARM2 track E: more unmodified Ubuntu system binaries
     * (coreutils + mawk, real libraries from the host).
     * Each runs with a real argv, exit 0 asserted; output
     * markers asserted in tests/boot_test.py. The mkdir/cp/
     * cat/rm sequence proves real directory+file mutation
     * in /home and cleans up after itself (idempotent
     * across boots of the same disk). */
    {
        const struct {
            const char *path;
            const char *const *argv;
            int argc;
        } sys_bins[] = {
            {"/bin/ls-sys",
             (const char *const[]){"ls", "-1", "/etc"}, 3},
            {"/bin/cat-sys",
             (const char *const[]){"cat", "/etc/motd"}, 2},
            {"/bin/head-sys",
             (const char *const[]){"head", "-n", "1",
                                   "/etc/passwd"}, 4},
            {"/bin/wc-sys",
             (const char *const[]){"wc", "-c", "/etc/motd"}, 3},
            {"/bin/mkdir-sys",
             (const char *const[]){"mkdir", "/home/glibc2-dir"},
             2},
            {"/bin/cp-sys",
             (const char *const[]){"cp", "/etc/motd",
                                   "/home/glibc2-dir/copy.txt"},
             3},
            {"/bin/cat-sys",
             (const char *const[]){"cat",
                                   "/home/glibc2-dir/copy.txt"},
             2},
            {"/bin/mawk-sys",
             (const char *const[]){"mawk", "-F:", "{print $1}",
                                   "/etc/passwd"}, 4},
            {"/bin/rm-sys",
             (const char *const[]){"rm",
                                   "/home/glibc2-dir/copy.txt"},
             2},
            {"/bin/rm-sys",
             (const char *const[]){"rm", "-d",
                                   "/home/glibc2-dir"}, 3},
        };
        for (unsigned i = 0;
             i < sizeof(sys_bins) / sizeof(sys_bins[0]); i++) {
            if (spawn_argv(sys_bins[i].path, sys_bins[i].argv,
                           sys_bins[i].argc, &code) != 0 ||
                code != 0) {
                klog(LOG_ERROR, "m6", "%s failed code=%d",
                     sys_bins[i].path, (int64_t)code);
                serial_puts("M6-SELFTEST-FAIL\n");
                return level;
            }
        }
    }
    serial_puts("COMPAT-GLIBC2-SYS-OK\n");
    task_sleep(2);

    /* LoadLibrary/TLS/CreateThread app. */
    if (spawn_wait("/bin/win-posix.exe", "win-posix", 0, &code) != 0 ||
        code != 21) {
        klog(LOG_ERROR, "m6", "win-posix failed code=%d",
             (int64_t)code);
        serial_puts("M6-SELFTEST-FAIL\n");
        return level;
    }
    serial_puts("COMPAT-WIN-POSIX-OK\n");
    task_sleep(2);
    klog(LOG_INFO, "m6", "frames after COMPAT-WIN-POSIX-OK: %u",
         frames_free_count());

    /* Orphaned zombie threads (clone) are reaped by idle
     * asynchronously; give it a few ticks before accounting. */
    task_sleep(5);
    uint64_t frames_after = frames_free_count();
    if (frames_after != frames_before) {
        klog(LOG_ERROR, "m6",
             "frame leak: before=%u after=%u",
             frames_before, frames_after);
        serial_puts("M6-SELFTEST-FAIL\n");
        return level;
    }
    serial_puts("COMPAT-REAP-OK\n");
    serial_puts("TUSHI-NEXT-M6-OK\n");
    return 6;
}
