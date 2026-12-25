/* M5 self-tests: exec from TushiFS, native SDK programs, shell,
 * permission enforcement, hostile image rejection. Runs after M4
 * when a filesystem is mounted; degraded (no panic) on failure,
 * like M4. Returns the milestone level reached (5 or less). */
#include <stddef.h>
#include "kernel.h"
#include "sched.h"
#include "process.h"
#include "log.h"
#include "serial.h"
#include "vfs.h"
#include "tushifs.h"
#include "tushi/syscall.h"

static int spawn_wait(const char *path, int argc,
                      const char *const *argv, int uid,
                      uint64_t force_base, int *code_out)
{
    spawn_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.path = path;
    opts.argc = argc;
    opts.argv = argv;
    opts.uid = uid;
    opts.gid = uid;
    opts.parent_pid = task_current()->id;
    opts.force_base = force_base;
    int pid = process_spawn(&opts);
    if (pid < 0)
        return pid;
    if (task_wait(pid, code_out) != 0)
        return -TUSHI_ESRCH;
    return 0;
}

int m5_selftest(void)
{
    if (!vfs_mounted()) {
        serial_puts("M5-SKIP-NODISK\n");
        return 3;
    }
    process_exec_warmup();
    tushi_stat_t st;
    if (vfs_stat_kernel("/bin/hello", &st) != 0) {
        serial_puts("M5-SKIP-NOFILES\n");
        return 4;
    }
    /* Executables get 0755 (mkimage already does; belt and braces
     * for images populated by older tools). */
    const char *bins[] = {"/bin/hello", "/bin/sh", "/bin/permtest",
                          "/bin/linux-hello", "/bin/win-hello.exe",
                          "/bin/win-bad.exe", NULL};
    for (int i = 0; bins[i]; i++)
        vfs_chmod_kernel(bins[i], 0755);

    /* /etc/secret mode 0600 for permtest (uid 1000 must be denied). */
    {
        tushifs_t *fs = vfs_root_fs();
        vfs_lock();
        if (tushifs_stat(fs, "/etc/secret", &(tushifs_stat_t){0}) != 0) {
            if (tushifs_create(fs, "/etc/secret", 0) == 0) {
                const char *secret = "top-secret\n";
                uint64_t wrote = 0;
                tushifs_write(fs, "/etc/secret", 0, secret,
                              kstrlen(secret), &wrote);
            }
        }
        tushifs_chmod(fs, "/etc/secret", 0600);
        vfs_unlock();
    }

    int code = -1;
    const char *hello_argv[] = {"hello", "world"};
    if (spawn_wait("/bin/hello", 2, hello_argv, 1000, 0, &code) != 0 ||
        code != 42) {
        klog(LOG_ERROR, "m5", "hello exec failed code=%d",
             (int64_t)code);
        serial_puts("M5-SELFTEST-FAIL\n");
        return 4;
    }
    serial_puts("EXEC-FS-OK\n");

    const char *sh_argv[] = {"sh", "--selftest"};
    if (spawn_wait("/bin/sh", 2, sh_argv, 1000, 0, &code) != 0 ||
        code != 0) {
        klog(LOG_ERROR, "m5", "shell selftest failed code=%d",
             (int64_t)code);
        serial_puts("M5-SELFTEST-FAIL\n");
        return 4;
    }
    /* SHELL-OK is printed by the shell itself. */

    const char *perm_argv[] = {"permtest"};
    if (spawn_wait("/bin/permtest", 1, perm_argv, 1000, 0, &code) != 0 ||
        code != 0) {
        klog(LOG_ERROR, "m5", "permtest failed code=%d",
             (int64_t)code);
        serial_puts("M5-SELFTEST-FAIL\n");
        return 4;
    }

    /* Hostile/truncated ELF must be refused, kernel alive. */
    spawn_opts_t bad;
    memset(&bad, 0, sizeof(bad));
    bad.path = "/bin/bad-elf";
    bad.uid = 1000;
    bad.gid = 1000;
    bad.parent_pid = task_current()->id;
    int rc = process_spawn(&bad);
    if (rc != -TUSHI_ENOEXEC) {
        klog(LOG_ERROR, "m5", "bad-elf spawn rc=%d", (int64_t)rc);
        if (rc > 0)
            task_wait(rc, &code);
        serial_puts("M5-SELFTEST-FAIL\n");
        return 4;
    }
    serial_puts("EXEC-REJECT-OK\n");

    /* PE importing a missing DLL must be refused cleanly. */
    if (vfs_stat_kernel("/bin/win-bad.exe", &st) == 0) {
        bad.path = "/bin/win-bad.exe";
        rc = process_spawn(&bad);
        if (rc != -TUSHI_ENOEXEC) {
            klog(LOG_ERROR, "m5", "win-bad spawn rc=%d", (int64_t)rc);
            if (rc > 0)
                task_wait(rc, &code);
            serial_puts("M5-SELFTEST-FAIL\n");
            return 4;
        }
        serial_puts("PE-REJECT-OK\n");
    }

    serial_puts("TUSHI-NEXT-M5-OK\n");
    return 5;
}
