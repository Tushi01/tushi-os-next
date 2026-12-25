/* updater — Tushi OS NEXT A/B kernel updater (M10), ring 3.
 *
 * Usage: updater apply <package.tupd> | rollback | status
 *
 * Packages are verified (SHA-256 + HMAC-SHA256 with the key in
 * /etc/update.key; symmetric authentication, NOT a public-key
 * signature — see kernel/update_pkg.h) before anything is written.
 * A verified kernel payload goes to ESP slot B (/KERNELB.ELF) and
 * \TUSHI.CFG flips to slot=b; slot A stays intact for rollback
 * (updater rollback flips the config back). The bootloader also
 * falls back to the other slot automatically if the selected one
 * is missing/invalid (RECOVERY-OK). Target allowlist: only
 * /KERNEL.ELF payloads are accepted, whatever the package claims. */
#include "tushi.h"
#include "disk_shim.h"
#include "fat32.h"
#include "update_pkg.h"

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
        /* Confine the blockdev window to the ESP partition itself:
         * a crafted BPB cannot reach the root partition. */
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

static int read_key(uint8_t *key, uint64_t cap, uint64_t *len_out)
{
    uint64_t len = 0;
    uint8_t *hex = read_whole_file("/etc/update.key", &len);
    if (!hex)
        return -1;
    uint64_t out = 0;
    int hi = -1;
    for (uint64_t i = 0; i < len; i++) {
        char c = (char)hex[i];
        int v;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
        else continue;
        if (hi < 0) {
            hi = v;
        } else {
            if (out >= cap) {
                free(hex);
                return -1;
            }
            key[out++] = (uint8_t)(hi * 16 + v);
            hi = -1;
        }
    }
    free(hex);
    if (out < 16)
        return -1;
    *len_out = out;
    return 0;
}

static uint32_t installed_version(void)
{
    uint64_t len = 0;
    uint8_t *buf = read_whole_file("/etc/update.version", &len);
    if (!buf)
        return 1; /* installer baseline */
    uint32_t v = 0;
    for (uint64_t i = 0; i < len && buf[i] >= '0' && buf[i] <= '9'; i++)
        v = v * 10 + (uint32_t)(buf[i] - '0');
    free(buf);
    return v ? v : 1;
}

static int write_cfg(const char *slot)
{
    char cfg[16];
    strcpy(cfg, "slot=");
    strcat(cfg, slot);
    strcat(cfg, "\n");
    return fat32_write_file(&g_esp, "/TUSHI.CFG",
                            (const uint8_t *)cfg, strlen(cfg));
}

static int do_apply(const char *pkg_path)
{
    uint8_t key[64];
    uint64_t key_len = 0;
    if (read_key(key, sizeof(key), &key_len) != 0) {
        printf("UPDATE-REJECTED no-key\n");
        return 1;
    }
    uint64_t pkg_len = 0;
    uint8_t *pkg = read_whole_file(pkg_path, &pkg_len);
    if (!pkg) {
        printf("UPDATE-REJECTED unreadable-package\n");
        return 1;
    }
    update_pkg_header_t hdr;
    int rc = update_pkg_verify(pkg, pkg_len, key, key_len, &hdr);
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
    /* Payload must at least be a plausible x86-64 ELF before we
     * point the bootloader at it (full validation in bootloader). */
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
    if (fat32_write_file(&g_esp, "/KERNELB.ELF",
                         pkg + UPDATE_PKG_HEADER_LEN,
                         hdr.payload_len) != 0) {
        printf("UPDATE-FAIL esp write\n");
        free(pkg);
        return 1;
    }
    free(pkg);
    if (write_cfg("b") != 0) {
        printf("UPDATE-FAIL cfg write\n");
        return 1;
    }
    /* Record previous version so rollback can restore it, then the
     * new installed version. Write failures are reported, not
     * ignored (review M9/M10). Note: version is committed at apply
     * time; trial-boot commit after successful B boot is NOT
     * implemented (declared limit). */
    {
        char pbuf[16];
        uint32_t pv = cur;
        int pp = 0;
        char ptmp[12];
        int pti = 0;
        if (pv == 0)
            ptmp[pti++] = '0';
        while (pv) {
            ptmp[pti++] = (char)('0' + pv % 10);
            pv /= 10;
        }
        while (pti)
            pbuf[pp++] = ptmp[--pti];
        pbuf[pp++] = '\n';
        pbuf[pp] = 0;
        int64_t pfd = open("/etc/update.prev",
                           TUSHI_OPEN_CREATE | TUSHI_OPEN_TRUNC);
        if (pfd < 0 || write(pfd, pbuf, (uint64_t)pp) != pp) {
            printf("UPDATE-FAIL prev version record\n");
            if (pfd >= 0)
                close(pfd);
            return 1;
        }
        close(pfd);
    }
    char vbuf[16];
    uint32_t v = hdr.package_version;
    int pos = 0;
    char tmp[12];
    int ti = 0;
    if (v == 0)
        tmp[ti++] = '0';
    while (v) {
        tmp[ti++] = (char)('0' + v % 10);
        v /= 10;
    }
    while (ti)
        vbuf[pos++] = tmp[--ti];
    vbuf[pos++] = '\n';
    vbuf[pos] = 0;
    int64_t fd = open("/etc/update.version",
                      TUSHI_OPEN_CREATE | TUSHI_OPEN_TRUNC);
    if (fd < 0 || write(fd, vbuf, (uint64_t)pos) != pos) {
        printf("UPDATE-FAIL version record\n");
        if (fd >= 0)
            close(fd);
        return 1;
    }
    close(fd);
    printf("UPDATE-OK version=%u slot=b\n", hdr.package_version);
    return 0;
}

static int do_rollback(void)
{
    if (mount_esp() != 0)
        return 1;
    uint64_t size = 0;
    if (fat32_file_size(&g_esp, "/KERNEL.ELF", &size) != 0 ||
        size == 0) {
        printf("ROLLBACK-FAIL slot A missing\n");
        return 1;
    }
    if (write_cfg("a") != 0) {
        printf("ROLLBACK-FAIL cfg write\n");
        return 1;
    }
    /* Restore pre-update version so the same package can be
     * re-applied after a rollback. */
    {
        uint64_t plen = 0;
        uint8_t *prev = read_whole_file("/etc/update.prev", &plen);
        if (prev) {
            int64_t fd = open("/etc/update.version",
                              TUSHI_OPEN_CREATE | TUSHI_OPEN_TRUNC);
            if (fd >= 0) {
                write(fd, prev, plen);
                close(fd);
            }
            free(prev);
        }
    }
    printf("ROLLBACK-OK slot=a\n");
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
    uint64_t sa = 0, sb = 0;
    fat32_file_size(&g_esp, "/KERNEL.ELF", &sa);
    fat32_file_size(&g_esp, "/KERNELB.ELF", &sb);
    printf("slot A kernel %llu bytes, slot B kernel %llu bytes\n",
           (unsigned long long)sa, (unsigned long long)sb);
    printf("installed package version %u\n", installed_version());
    printf("UPDATER-STATUS-OK\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[1], "apply") == 0)
        return do_apply(argv[2]);
    if (argc >= 2 && strcmp(argv[1], "rollback") == 0)
        return do_rollback();
    if (argc >= 2 && strcmp(argv[1], "status") == 0)
        return do_status();
    printf("usage: updater apply <pkg> | rollback | status\n");
    return 1;
}
