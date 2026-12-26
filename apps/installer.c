/* installer — Tushi OS NEXT installer (M10), ring 3.
 *
 * Usage: installer <disk-index> --yes [username]
 *
 * DESTRUCTIVE to the target disk: writes a GPT with a 40 MiB ESP
 * (FAT32: EFI/BOOT/BOOTX64.EFI, KERNEL.ELF slot A, TUSHI.CFG) and a
 * TushiFS root partition with /bin, /lib, /etc and the initial user
 * config. Payloads come from the live filesystem (install dir for
 * bootloader+kernel, bin dir for the system). Refuses to run without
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

/* Compat runtime libraries (review: user32/dynamic loader were
 * live-only, so an installed system could not run win-gui or
 * dynamically linked Linux apps at all). Test apps/fixtures
 * (linux-posix, win-posix, testdll, ...) stay live-only. */
static const char *const lib_files[] = {
    "/lib/kernel32.dll", "/lib/user32.dll",
    "/lib/ld-tushi.so.1", "/lib/libtushilinux.so.1", NULL
};

static int copy_to_tushifs(tushifs_t *fs, const char *path, int exec)
{
    uint64_t len = 0;
    uint8_t *data = read_whole_file(path, &len);
    if (!data) {
        printf("installer: cannot read %s\n", path);
        return -1;
    }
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
        return fail("target disk too small (need >= 72 MiB)");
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
    for (int i = 0; system_files[i]; i++) {
        tushi_stat_t st;
        if (stat(system_files[i], &st) != 0 || st.is_dir) {
            printf("installer: preflight missing %s\n", system_files[i]);
            return fail("preflight: system file missing");
        }
    }
    for (int i = 0; lib_files[i]; i++) {
        tushi_stat_t st;
        if (stat(lib_files[i], &st) != 0 || st.is_dir) {
            printf("installer: preflight missing %s\n", lib_files[i]);
            return fail("preflight: library missing");
        }
    }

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
                          "/lib", "/etc", "/tmp", "/var",
                          "/var/tmp", "/dev", "/proc", "/run",
                          "/run/user", "/root",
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
                        0) != 0)
        return fail("FHS symlinks");
    for (int i = 0; system_files[i]; i++)
        if (copy_to_tushifs(&fs, system_files[i], 1) != 0)
            return fail("system copy");
    for (int i = 0; lib_files[i]; i++)
        if (copy_to_tushifs(&fs, lib_files[i], 0) != 0)
            return fail("library copy");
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
