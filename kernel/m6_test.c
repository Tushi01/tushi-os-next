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
