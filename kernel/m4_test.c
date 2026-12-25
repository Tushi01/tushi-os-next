/* M4 self-tests: PCI/VirtIO/TushiFS/VFS, run by init after M3.
 * Persistence protocol with tests/boot_test.py: the same disk image
 * is booted twice. First boot writes the selftest persist file and
 * emits PERSIST-WROTE; second boot verifies it byte-for-byte and
 * emits PERSIST-OK. A corrupt image boot emits
 * TUSHIFS-CORRUPT-REJECTED and still reaches BOOT-OK without M4-OK.
 * No disk emits M4-SKIP-NODISK. Storage failures NEVER panic the
 * boot (M4 review finding 2): they log M4-SELFTEST-FAIL and the
 * system continues degraded. All selftest files live under
 * /.tushi-selftest* names so user files are never touched. */
#include <stddef.h>
#include "kernel.h"
#include "sched.h"
#include "process.h"
#include "log.h"
#include "serial.h"
#include "vfs.h"
#include "tushifs.h"
#include "testprog.h"
#include "testprog_elf.h"

#define CHECK(cond, msg) do { if (!(cond)) { \
    klog(LOG_ERROR, "m4", "selftest fail: %s", msg); goto fail; } } while (0)
#define CHECKR(cond, msg) do { if (!(cond)) { \
    klog(LOG_ERROR, "m4", "selftest fail: %s", msg); return -1; } } while (0)

static uint8_t pattern_byte(uint64_t i)
{
    return (uint8_t)((i * 131 + (i >> 8) * 17 + 0x5a) & 0xff);
}

#define PERSIST_SIZE (200 * 1024) /* > 12 direct blocks: indirect */

static int write_pattern_file(tushifs_t *fs, const char *path,
                               uint64_t size)
{
    static uint8_t buf[4096];
    uint64_t off = 0;
    while (off < size) {
        uint64_t chunk = size - off;
        if (chunk > sizeof(buf))
            chunk = sizeof(buf);
        for (uint64_t i = 0; i < chunk; i++)
            buf[i] = pattern_byte(off + i);
        uint64_t wrote = 0;
        int rc = tushifs_write(fs, path, off, buf, chunk, &wrote);
        CHECKR(rc == 0 && wrote == chunk, "FS WRITE FAILED");
        off += chunk;
    }
    return 0;
}

static int verify_pattern_file(tushifs_t *fs, const char *path,
                                uint64_t size)
{
    static uint8_t buf[4096];
    tushifs_stat_t st;
    CHECKR(tushifs_stat(fs, path, &st) == 0, "FS STAT FAILED");
    CHECKR(st.size == size && !st.is_dir, "FS SIZE WRONG");
    uint64_t off = 0;
    while (off < size) {
        uint64_t chunk = size - off;
        if (chunk > sizeof(buf))
            chunk = sizeof(buf);
        uint64_t got = 0;
        int rc = tushifs_read(fs, path, off, buf, chunk, &got);
        CHECKR(rc == 0 && got == chunk, "FS READ FAILED");
        for (uint64_t i = 0; i < chunk; i++)
            CHECKR(buf[i] == pattern_byte(off + i),
                  "FS CONTENT MISMATCH");
        off += chunk;
    }
    return 0;
}

static int list_count_cb(void *ctx, const char *name, int is_dir,
                         uint64_t size)
{
    (void)name;
    (void)is_dir;
    (void)size;
    (*(int *)ctx)++;
    return 0;
}

static int g_m4_locked;

/* Production storage init (always runs): PCI scan, disk
 * registry, root mount. Returns the vfs_init code. */
int m4_storage_init(void)
{
    int rc = vfs_init();
    if (rc == 1) {
        serial_puts("M4-SKIP-NODISK\n");
        return rc;
    }
    serial_puts("PCI-OK\n");
    if (rc == 2) {
        serial_puts("TUSHIFS-CORRUPT-REJECTED\n");
        return rc;
    }
    if (rc != 0 || !vfs_mounted()) {
        klog(LOG_ERROR, "m4", "storage unavailable rc=%d, degraded",
             (int64_t)rc);
        serial_puts("STORAGE-FAIL\n");
        return rc;
    }
    serial_puts("VIRTIO-BLK-OK\n");
    return rc;
}

/* Destructive persistence self-test: live/test gate only (M11 F4).
 * Call only after m4_storage_init() mounted a writable root. */
void m4_selftest(void)
{
    if (!vfs_mounted())
        return;
    if (vfs_read_only()) {
        serial_puts("M4-SKIP-READONLY\n");
        return;
    }

    tushifs_t *fs = vfs_root_fs();
    vfs_lock();
    g_m4_locked = 1;

    /* Persistence: write on first boot, verify on second. */
    tushifs_stat_t st;
    int persist_exists =
        tushifs_stat(fs, "/.tushi-selftest-persist.bin", &st) == 0;
    if (!persist_exists) {
        CHECK(tushifs_create(fs, "/.tushi-selftest-persist.bin", 0) == 0,
              "PERSIST CREATE FAILED");
        CHECK(write_pattern_file(fs, "/.tushi-selftest-persist.bin", PERSIST_SIZE) == 0, "PATTERN WRITE");
        serial_puts("PERSIST-WROTE\n");
    } else {
        CHECK(verify_pattern_file(fs, "/.tushi-selftest-persist.bin", PERSIST_SIZE) == 0, "PATTERN VERIFY");
        serial_puts("PERSIST-OK\n");
    }

    /* Directory + files + list + delete/recreate accounting. */
    uint64_t free_before = tushifs_free_blocks(fs);
    if (tushifs_stat(fs, "/.tushi-selftest-dir", &st) != 0)
        CHECK(tushifs_create(fs, "/.tushi-selftest-dir", 1) == 0,
              "MKDIR FAILED");
    for (int i = 0; i < 3; i++) {
        char path[40] = "/.tushi-selftest-dir/file0";
        path[25] = (char)('0' + i);
        if (tushifs_stat(fs, path, &st) == 0)
            CHECK(tushifs_unlink(fs, path) == 0, "UNLINK OLD FAILED");
        CHECK(tushifs_create(fs, path, 0) == 0, "CREATE FAILED");
        CHECK(write_pattern_file(fs, path, 5000 + (uint64_t)i * 3000) == 0, "PATTERN WRITE");
        CHECK(verify_pattern_file(fs, path, 5000 + (uint64_t)i * 3000) == 0, "PATTERN VERIFY");
    }
    int count = 0;
    CHECK(tushifs_list(fs, "/.tushi-selftest-dir", list_count_cb, &count) == 0 &&
          count == 3, "LISTDIR COUNT WRONG");

    /* Truncate down and up (zero-fill). */
    CHECK(tushifs_truncate(fs, "/.tushi-selftest-dir/file0", 100) == 0,
          "TRUNCATE DOWN FAILED");
    CHECK(verify_pattern_file(fs, "/.tushi-selftest-dir/file0", 100) == 0, "PATTERN VERIFY");
    CHECK(tushifs_truncate(fs, "/.tushi-selftest-dir/file0", 8192) == 0,
          "TRUNCATE UP FAILED");
    {
        uint8_t buf[64];
        uint64_t got = 0;
        CHECK(tushifs_read(fs, "/.tushi-selftest-dir/file0", 8000, buf, 64,
                           &got) == 0 && got == 64,
              "TRUNCATE READ FAILED");
        for (int i = 0; i < 64; i++)
            CHECK(buf[i] == 0, "TRUNCATE ZERO-FILL FAILED");
    }

    /* Delete frees blocks; recreate works. */
    uint64_t free_mid = tushifs_free_blocks(fs);
    CHECK(tushifs_unlink(fs, "/.tushi-selftest-dir/file1") == 0, "UNLINK FAILED");
    CHECK(tushifs_free_blocks(fs) > free_mid,
          "UNLINK DID NOT FREE BLOCKS");
    CHECK(tushifs_create(fs, "/.tushi-selftest-dir/file1", 0) == 0,
          "RECREATE FAILED");
    CHECK(write_pattern_file(fs, "/.tushi-selftest-dir/file1", 12345) == 0, "PATTERN WRITE");
    CHECK(verify_pattern_file(fs, "/.tushi-selftest-dir/file1", 12345) == 0, "PATTERN VERIFY");
    klog(LOG_INFO, "m4", "fs blocks total=%u free=%u (before=%u)",
         tushifs_total_blocks(fs), tushifs_free_blocks(fs),
         free_before);
    vfs_unlock();
    g_m4_locked = 0;
    serial_puts("TUSHIFS-OK\n");

    /* Ring-3 file access through the fd syscalls. */
    int pid = process_create(testprog_elf, testprog_elf_len,
                             TP_FILE, "fileuser");
    CHECK(pid > 0, "FILE USER CREATE FAILED");
    int code;
    CHECK(task_wait(pid, &code) == 0 && code == 0,
          "FILE USER FAILED");
    serial_puts("VFS-OK\n");
    serial_puts("TUSHI-NEXT-M4-OK\n");
    return;
fail:
    /* Degraded boot: no M4-OK, kernel continues (finding 2). The
     * fs mutex may or may not be held here; unlock only if the
     * failure happened inside the locked section. */
    if (g_m4_locked) {
        vfs_unlock();
        g_m4_locked = 0;
    }
    serial_puts("M4-SELFTEST-FAIL\n");
}
