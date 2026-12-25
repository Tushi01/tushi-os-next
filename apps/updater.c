/* updater — Tushi OS NEXT A/B kernel updater (M10+M11), ring 3.
 * Runs as root via serviced (ADR-010); refuses non-root.
 *
 * Usage: updater apply <package.tupd> | rollback | status |
 *        confirm
 *
 * Packages (format v2) are verified BEFORE anything is written:
 * Ed25519 signature + detached kernel signature against the
 * embedded public key (published TEST key until provisioning,
 * crypto/update_key.h), key id, payload SHA-256, target allowlist
 * (/KERNEL.ELF only), monotonic version. Legacy v1 HMAC packages
 * are rejected explicitly (UPDATE-REJECTED legacy-hmac).
 *
 * Trial boot (ADR-011): apply writes the NON-committed slot
 * (KERNEL.ELF/KERNELB.ELF + .SIG; review fix: always writing B
 * overwrote the committed kernel on the second update) and only
 * then TRIAL.CFG (trial=<slot>, tries=0,
 * version=N). The committed slot in TUSHI.CFG and the installed
 * version do NOT change at apply time. The bootloader increments
 * tries before each trial boot; after 3 unconfirmed attempts it
 * rolls back automatically. The kernel spawns `updater confirm`
 * only after the desktop is up: confirm flips TUSHI.CFG to the
 * trial slot, clears TRIAL.CFG and commits the version
 * (BOOT-CONFIRMED). Rollback clears any trial, points TUSHI.CFG
 * at slot A and restores the previous committed version. */
#include "tushi.h"
#include "disk_shim.h"
#include "fat32.h"
#include "update_pkg.h"
#include "update_key.h"

static fat32_t g_esp;
static disk_shim_ctx_t g_ctx;
static blockdev_t g_dev;

static int mount_esp(void)
{
    for (uint64_t i = 0; i < 8; i++) {
        tushi_disk_info_t info;
        if (disk_info(i, &info) != 0)
            continue;
        if (!info.is_root)
            continue;
        if (info.esp_lba == 0) {
            printf("updater: root disk has no ESP (not installed?)\n");
            return -1;
        }
        shim_init(&g_dev, &g_ctx, i, info.esp_lba, info.esp_sectors);
        if (fat32_mount(&g_esp, &g_dev, 0) != 0) {
            printf("updater: ESP mount failed\n");
            return -1;
        }
        return 0;
    }
    printf("updater: no root disk found\n");
    return -1;
}

static uint32_t read_version_file(const char *path, uint32_t fallback)
{
    uint64_t len = 0;
    uint8_t *buf = read_whole_file(path, &len);
    if (!buf)
        return fallback;
    uint32_t v = 0;
    for (uint64_t i = 0; i < len && buf[i] >= '0' && buf[i] <= '9'; i++) {
        v = v * 10 + (uint32_t)(buf[i] - '0');
        if (v > 1000000u)
            v = 1000000u; /* saturate: no wrap to a small version */
    }
    free(buf);
    return v ? v : fallback;
}

static int write_version_file(const char *path, uint32_t v)
{
    char buf[16];
    char tmp[12];
    int pos = 0, ti = 0;
    if (v == 0)
        tmp[ti++] = '0';
    while (v) {
        tmp[ti++] = (char)('0' + v % 10);
        v /= 10;
    }
    while (ti)
        buf[pos++] = tmp[--ti];
    buf[pos++] = '\n';
    buf[pos] = 0;
    int64_t fd = open(path, TUSHI_OPEN_CREATE | TUSHI_OPEN_TRUNC);
    if (fd < 0)
        return -1;
    int ok = write(fd, buf, (uint64_t)pos) == pos;
    close(fd);
    return ok ? 0 : -1;
}

static uint32_t installed_version(void)
{
    return read_version_file("/etc/update.version", 1);
}

static int write_cfg_slot(char slot)
{
    char cfg[8] = {'s', 'l', 'o', 't', '=', slot, '\n', 0};
    return fat32_write_file(&g_esp, "/TUSHI.CFG",
                            (const uint8_t *)cfg, 7);
}

/* Committed slot from TUSHI.CFG (default 'a', strict-ish parse
 * mirroring the bootloader). */
static char committed_slot(void)
{
    static uint8_t buf[64];
    uint64_t len = 0;
    if (fat32_read_file(&g_esp, "/TUSHI.CFG", buf, sizeof(buf) - 1,
                        &len) != 0)
        return 'a';
    if (len >= 6 && memcmp(buf, "slot=", 5) == 0 &&
        (buf[5] == 'a' || buf[5] == 'b') &&
        (len == 6 || (len == 7 && buf[6] == '\n')))
        return (char)buf[5];
    return 'a';
}

static int write_trial(char slot, uint32_t tries, uint32_t version)
{
    char buf[64];
    int o = 0;
    const char *pre = "trial=";
    while (*pre)
        buf[o++] = *pre++;
    buf[o++] = slot;
    pre = "\ntries=";
    while (*pre)
        buf[o++] = *pre++;
    buf[o++] = (char)('0' + tries); /* tries is 0..3 */
    pre = "\nversion=";
    while (*pre)
        buf[o++] = *pre++;
    char tmp[12];
    int ti = 0;
    uint32_t v = version;
    if (v == 0)
        tmp[ti++] = '0';
    while (v) {
        tmp[ti++] = (char)('0' + v % 10);
        v /= 10;
    }
    while (ti)
        buf[o++] = tmp[--ti];
    buf[o++] = '\n';
    buf[o] = 0;
    return fat32_write_file(&g_esp, "/TRIAL.CFG",
                            (const uint8_t *)buf, (uint64_t)o);
}

static int clear_trial(void)
{
    return fat32_write_file(&g_esp, "/TRIAL.CFG",
                            (const uint8_t *)"trial=none\n", 11);
}

/* Parse TRIAL.CFG. Returns 1 when a trial is pending. */
static int read_trial(char *slot, uint32_t *tries, uint32_t *version)
{
    static uint8_t buf[96];
    uint64_t len = 0;
    if (fat32_read_file(&g_esp, "/TRIAL.CFG", buf, sizeof(buf) - 1,
                        &len) != 0)
        return 0;
    buf[len] = 0;
    if (len < 8 || memcmp(buf, "trial=", 6) != 0 ||
        (buf[6] != 'a' && buf[6] != 'b'))
        return 0;
    *slot = (char)buf[6];
    *tries = 0;
    *version = 0;
    const char *p = (const char *)buf;
    for (uint64_t i = 0; i + 6 < len; i++) {
        if (memcmp(p + i, "tries=", 6) == 0 &&
            p[i + 6] >= '0' && p[i + 6] <= '9')
            *tries = (uint32_t)(p[i + 6] - '0');
        if (i + 8 < len && memcmp(p + i, "version=", 8) == 0) {
            uint32_t v = 0;
            for (uint64_t j = i + 8; j < len && p[j] >= '0' &&
                 p[j] <= '9'; j++) {
                v = v * 10 + (uint32_t)(p[j] - '0');
                if (v > 1000000u)
                    v = 1000000u;
            }
            *version = v;
        }
    }
    return 1;
}

static int do_apply(const char *pkg_path)
{
    uint64_t pkg_len = 0;
    uint8_t *pkg = read_whole_file(pkg_path, &pkg_len);
    if (!pkg) {
        printf("UPDATE-REJECTED unreadable-package\n");
        return 1;
    }
    if (update_pkg_is_legacy(pkg, pkg_len)) {
        printf("UPDATE-REJECTED legacy-hmac\n");
        free(pkg);
        return 1;
    }
    update_pkg_header_t hdr;
    int rc = update_pkg_verify(pkg, pkg_len, TUSHI_UPDATE_PUBKEY,
                               TUSHI_UPDATE_KEY_ID, &hdr);
    if (rc != UPDATE_PKG_OK) {
        printf("UPDATE-REJECTED verify rc=%d\n", rc);
        free(pkg);
        return 1;
    }
    if (strcmp(hdr.target, "/KERNEL.ELF") != 0) {
        printf("UPDATE-REJECTED target %s not allowed\n", hdr.target);
        free(pkg);
        return 1;
    }
    uint32_t cur = installed_version();
    if (hdr.package_version <= cur) {
        printf("UPDATE-REJECTED version %u <= installed %u\n",
               hdr.package_version, cur);
        free(pkg);
        return 1;
    }
    {
        const uint8_t *pl = pkg + UPDATE_PKG_HEADER_LEN;
        if (hdr.payload_len < 64 || pl[0] != 0x7f || pl[1] != 'E' ||
            pl[2] != 'L' || pl[3] != 'F' || pl[4] != 2 ||
            pl[18] != 62 || pl[19] != 0) {
            printf("UPDATE-REJECTED payload not x86-64 ELF\n");
            free(pkg);
            return 1;
        }
    }
    if (mount_esp() != 0) {
        free(pkg);
        return 1;
    }
    {
        char slot;
        uint32_t tries, version;
        if (read_trial(&slot, &tries, &version) == 1) {
            printf("UPDATE-REJECTED trial-pending slot=%c "
                   "version=%u\n", slot, version);
            free(pkg);
            return 1;
        }
    }
    char target = committed_slot() == 'b' ? 'a' : 'b';
    const char *kern_path = target == 'b' ? "/KERNELB.ELF"
                                          : "/KERNEL.ELF";
    const char *sig_path = target == 'b' ? "/KERNELB.SIG"
                                         : "/KERNEL.SIG";
    if (fat32_write_file(&g_esp, kern_path,
                         pkg + UPDATE_PKG_HEADER_LEN,
                         hdr.payload_len) != 0 ||
        fat32_write_file(&g_esp, sig_path, hdr.kernel_sig,
                         ED25519_SIG_SIZE) != 0) {
        printf("UPDATE-FAIL esp write\n");
        free(pkg);
        return 1;
    }
    free(pkg);
    /* Prev version recorded before arming; installed version
     * commits only on BOOT-CONFIRMED. TRIAL.CFG last: it is the
     * arm switch, everything before it is inert. */
    if (write_version_file("/etc/update.prev", cur) != 0) {
        printf("UPDATE-FAIL prev version record\n");
        return 1;
    }
    if (write_trial(target, 0, hdr.package_version) != 0) {
        printf("UPDATE-FAIL trial write\n");
        return 1;
    }
    printf("UPDATE-OK version=%u slot=%c trial tries=0\n",
           hdr.package_version, target);
    return 0;
}

static int do_confirm(void)
{
    if (mount_esp() != 0)
        return 1;
    char slot;
    uint32_t tries, version;
    if (read_trial(&slot, &tries, &version) != 1) {
        printf("BOOT-CONFIRMED none (no trial pending)\n");
        return 0;
    }
    /* A trial naming the already-committed slot was never booted
     * as a trial (bootloader ignores it): confirming it would
     * commit a version that never ran. Refuse. */
    if (slot == committed_slot() || version == 0) {
        printf("CONFIRM-FAIL trial slot=%c version=%u not bootable\n",
               slot, version);
        return 1;
    }
    /* Committed slot first, then clear trial, then commit the
     * version: a crash between steps re-boots the proven kernel
     * or re-confirms harmlessly. */
    if (write_cfg_slot(slot) != 0) {
        printf("CONFIRM-FAIL cfg write\n");
        return 1;
    }
    if (clear_trial() != 0) {
        printf("CONFIRM-FAIL trial clear\n");
        return 1;
    }
    if (write_version_file("/etc/update.version", version) != 0) {
        printf("CONFIRM-FAIL version commit\n");
        return 1;
    }
    printf("BOOT-CONFIRMED slot=%c version=%u tries=%u\n", slot,
           version, tries);
    return 0;
}

static int do_rollback(void)
{
    if (mount_esp() != 0)
        return 1;
    char committed = committed_slot();
    char slot;
    uint32_t tries, version;
    if (read_trial(&slot, &tries, &version) == 1) {
        /* Trial pending: cancel it, stay on the committed slot.
         * The installed version was never committed, so nothing
         * else changes. */
        if (clear_trial() != 0) {
            printf("ROLLBACK-FAIL cfg write\n");
            return 1;
        }
        printf("ROLLBACK-OK slot=%c (trial cancelled)\n", committed);
        return 0;
    }
    /* No trial: roll back to the other slot (review fix: this
     * used to hardcode slot A, wrong after a B->A update). */
    char target = committed == 'b' ? 'a' : 'b';
    uint64_t size = 0;
    const char *kern_path = target == 'b' ? "/KERNELB.ELF"
                                          : "/KERNEL.ELF";
    if (fat32_file_size(&g_esp, kern_path, &size) != 0 ||
        size == 0) {
        printf("ROLLBACK-FAIL slot %c missing\n", target);
        return 1;
    }
    if (clear_trial() != 0 || write_cfg_slot(target) != 0) {
        printf("ROLLBACK-FAIL cfg write\n");
        return 1;
    }
    uint32_t prev = read_version_file("/etc/update.prev", 0);
    if (prev && write_version_file("/etc/update.version", prev) != 0) {
        printf("ROLLBACK-FAIL version restore\n");
        return 1;
    }
    printf("ROLLBACK-OK slot=%c\n", target);
    return 0;
}

static int do_status(void)
{
    if (mount_esp() != 0)
        return 1;
    static uint8_t cfg[64];
    uint64_t len = 0;
    if (fat32_read_file(&g_esp, "/TUSHI.CFG", cfg, sizeof(cfg) - 1,
                        &len) == 0) {
        cfg[len] = 0;
        printf("cfg: %s", (char *)cfg);
    } else {
        printf("cfg: (none, slot a default)\n");
    }
    char slot;
    uint32_t tries, version;
    if (read_trial(&slot, &tries, &version) == 1)
        printf("trial pending slot=%c tries=%u version=%u\n", slot,
               tries, version);
    else
        printf("trial: none\n");
    uint64_t sa = 0, sb = 0;
    fat32_file_size(&g_esp, "/KERNEL.ELF", &sa);
    fat32_file_size(&g_esp, "/KERNELB.ELF", &sb);
    printf("slot A kernel %llu bytes, slot B kernel %llu bytes\n",
           (unsigned long long)sa, (unsigned long long)sb);
    printf("installed package version %u\n", installed_version());
    printf("signing key %s (test key until provisioning)\n",
           TUSHI_UPDATE_KEY_ID);
    printf("UPDATER-STATUS-OK\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (getuid() != 0) {
        printf("updater: must run as root (via serviced/admin)\n");
        return 1;
    }
    if (argc >= 3 && strcmp(argv[1], "apply") == 0)
        return do_apply(argv[2]);
    if (argc >= 2 && strcmp(argv[1], "confirm") == 0)
        return do_confirm();
    if (argc >= 2 && strcmp(argv[1], "rollback") == 0)
        return do_rollback();
    if (argc >= 2 && strcmp(argv[1], "status") == 0)
        return do_status();
    printf("usage: updater apply <pkg> | confirm | rollback | "
           "status\n");
    return 1;
}
