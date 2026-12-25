/* Host tests for fs/fat32.c, kernel/sha256.c and kernel/update_pkg.h
 * on an in-memory RAM disk (M10 libraries).
 * Standalone main; build e.g.:
 *   gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *       -Idrivers -Ifs -Ikernel tests/host/test_fat32.c \
 *       fs/fat32.c kernel/sha256.c -o /tmp/test_fat32 && /tmp/test_fat32
 * Prints PASS/FAIL counts; exit code is non-zero if anything failed. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fat32.h"
#include "sha256.h"
#include "update_pkg.h"

static int passed, failed;
#define CHECK(name, cond) do { \
    if (cond) { passed++; printf("PASS %s\n", name); } \
    else { failed++; printf("FAIL %s (line %d)\n", name, __LINE__); } \
} while (0)

/* ---- RAM disk ---- */

typedef struct {
    uint8_t *data;
    uint64_t sectors;
    int flushes;
} ramdisk_t;

static int ram_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    ramdisk_t *r = (ramdisk_t *)ctx;
    if (lba + count > r->sectors)
        return -1;
    memcpy(buf, r->data + lba * 512u, (size_t)count * 512u);
    return 0;
}

static int ram_write(void *ctx, uint64_t lba, uint32_t count,
                     const void *buf)
{
    ramdisk_t *r = (ramdisk_t *)ctx;
    if (lba + count > r->sectors)
        return -1;
    memcpy(r->data + lba * 512u, buf, (size_t)count * 512u);
    return 0;
}

static int ram_flush(void *ctx)
{
    ((ramdisk_t *)ctx)->flushes++;
    return 0;
}

static blockdev_t make_dev(ramdisk_t *r, uint64_t bytes)
{
    blockdev_t dev;
    r->data = (uint8_t *)calloc(1, (size_t)bytes);
    r->sectors = bytes / 512u;
    r->flushes = 0;
    dev.ctx = r;
    dev.sector_count = r->sectors;
    dev.read = ram_read;
    dev.write = ram_write;
    dev.flush = ram_flush;
    return dev;
}

static uint8_t pattern_byte(uint64_t i, uint32_t seed)
{
    return (uint8_t)(((i * 131u) ^ (i >> 8) ^ (seed * 37u) ^ 0x5Au) & 0xFFu);
}

static void fill_pattern(uint8_t *buf, uint64_t len, uint32_t seed)
{
    uint64_t i;
    for (i = 0; i < len; i++)
        buf[i] = pattern_byte(i, seed);
}

static int check_pattern(const uint8_t *buf, uint64_t len, uint32_t seed)
{
    uint64_t i;
    for (i = 0; i < len; i++) {
        if (buf[i] != pattern_byte(i, seed))
            return 0;
    }
    return 1;
}

static int hex_eq(const uint8_t *digest, const char *hex)
{
    static const char digits[] = "0123456789abcdef";
    int i;
    for (i = 0; i < 32; i++) {
        if (hex[i * 2] != digits[digest[i] >> 4] ||
            hex[i * 2 + 1] != digits[digest[i] & 0xF])
            return 0;
    }
    return hex[64] == '\0';
}

/* ---- SHA-256 / HMAC vectors ---- */

static void test_sha256(void)
{
    uint8_t digest[32];
    sha256_t ctx;
    int i;

    sha256_oneshot("", 0, digest);
    CHECK("sha256 empty", hex_eq(digest,
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    sha256_oneshot("abc", 3, digest);
    CHECK("sha256 abc", hex_eq(digest,
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    /* FIPS 180-4 two-block example (56 bytes, padding spills over). */
    sha256_oneshot("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
                   56, digest);
    CHECK("sha256 fips 56-byte", hex_eq(digest,
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    /* One million 'a', streamed in odd-sized chunks. */
    sha256_init(&ctx);
    for (i = 0; i < 1000000 / 7; i++)
        sha256_update(&ctx, "aaaaaaa", 7);
    sha256_update(&ctx, "a", 1000000 % 7);
    sha256_final(&ctx, digest);
    CHECK("sha256 million a streamed", hex_eq(digest,
        "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

static void test_hmac(void)
{
    uint8_t digest[32];
    uint8_t key[131];
    int i;

    /* RFC 4231 test case 1. */
    memset(key, 0x0b, 20);
    hmac_sha256(key, 20, "Hi There", 8, digest);
    CHECK("hmac rfc4231 case1", hex_eq(digest,
        "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));
    /* RFC 4231 test case 2. */
    hmac_sha256("Jefe", 4, "what do ya want for nothing?", 28, digest);
    CHECK("hmac rfc4231 case2", hex_eq(digest,
        "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
    /* RFC 4231 test case 6: key longer than the block size. */
    for (i = 0; i < 131; i++)
        key[i] = 0xaa;
    hmac_sha256(key, 131,
                "Test Using Larger Than Block-Size Key - Hash Key First",
                54, digest);
    CHECK("hmac rfc4231 case6 long key", hex_eq(digest,
        "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"));
}

/* ---- update package format (vector produced by tools/update_pkg.py:
 * key = bytes 0..31, payload "TUSHI-UPDATE-TEST-PAYLOAD", version 7,
 * target /KERNEL.ELF) ---- */

static void test_update_pkg(void)
{
    static const uint8_t header[UPDATE_PKG_HEADER_LEN] = {
        0x54, 0x55, 0x50, 0x44, 0x80, 0x00, 0x00, 0x00,
        0x01, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00,
        0x19, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xdf, 0x67, 0xff, 0x25, 0xf5, 0x9f, 0xa2, 0xcc,
        0xe7, 0xaa, 0x4e, 0xbd, 0xb3, 0x31, 0x3f, 0xda,
        0x09, 0xe9, 0x69, 0x40, 0x3c, 0x37, 0x2e, 0x7d,
        0x87, 0xfe, 0xf6, 0xe6, 0x24, 0x2c, 0x75, 0x62,
        0xc7, 0x9d, 0xb1, 0xa1, 0xa9, 0xc7, 0x47, 0x2c,
        0x20, 0xba, 0x35, 0x13, 0x97, 0xd2, 0xae, 0x1a,
        0x8a, 0xcb, 0x49, 0xb5, 0x1f, 0x2f, 0x65, 0x81,
        0xf5, 0xe9, 0xb3, 0x6f, 0x62, 0x0e, 0x92, 0xe5,
        0x2f, 0x4b, 0x45, 0x52, 0x4e, 0x45, 0x4c, 0x2e,
        0x45, 0x4c, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    static const char payload[] = "TUSHI-UPDATE-TEST-PAYLOAD";
    uint8_t pkg[UPDATE_PKG_HEADER_LEN + 25];
    uint8_t key[32];
    update_pkg_header_t hdr;
    int i;

    for (i = 0; i < 32; i++)
        key[i] = (uint8_t)i;
    memcpy(pkg, header, sizeof(header));
    memcpy(pkg + UPDATE_PKG_HEADER_LEN, payload, 25);

    CHECK("update pkg parse python vector",
          update_pkg_parse(pkg, sizeof(pkg), &hdr) == UPDATE_PKG_OK &&
          hdr.format_version == 1 && hdr.package_version == 7 &&
          hdr.payload_len == 25 && strcmp(hdr.target, "/KERNEL.ELF") == 0);
    CHECK("update pkg verify python vector",
          update_pkg_verify(pkg, sizeof(pkg), key, sizeof(key), &hdr) ==
              UPDATE_PKG_OK);
    pkg[UPDATE_PKG_HEADER_LEN] ^= 0xFF;
    CHECK("update pkg tampered payload rejected",
          update_pkg_verify(pkg, sizeof(pkg), key, sizeof(key), NULL) ==
              UPDATE_PKG_ERR_DIGEST);
    pkg[UPDATE_PKG_HEADER_LEN] ^= 0xFF;
    key[0] ^= 0xFF;
    CHECK("update pkg wrong key rejected",
          update_pkg_verify(pkg, sizeof(pkg), key, sizeof(key), NULL) ==
              UPDATE_PKG_ERR_HMAC);
    key[0] ^= 0xFF;
    CHECK("update pkg trailing byte rejected",
          update_pkg_verify(pkg, sizeof(pkg) - 1, key, sizeof(key), NULL) ==
              UPDATE_PKG_ERR_SIZE);
    pkg[0] = 'X';
    CHECK("update pkg bad magic rejected",
          update_pkg_parse(pkg, sizeof(pkg), &hdr) == UPDATE_PKG_ERR_MAGIC);
}

/* ---- FAT32 ---- */

#define DISK_BYTES   (80u << 20)
#define PART_START   2048u                    /* 1 MiB offset */
#define PART_SECTORS ((64u << 20) / 512u)     /* 64 MiB ESP */

static void test_fat32(void)
{
    ramdisk_t ram;
    blockdev_t dev = make_dev(&ram, DISK_BYTES);
    fat32_t fs;
    uint8_t *big = (uint8_t *)malloc(4u << 20);
    uint8_t *back = (uint8_t *)malloc(4u << 20);
    uint64_t size = 0, len = 0;
    int i, rc;

    CHECK("ram disk allocated", ram.data != NULL && big != NULL &&
          back != NULL);

    /* Format validation. */
    CHECK("format too small for FAT32 rejected",
          fat32_format(&dev, PART_START, (16u << 20) / 512u, NULL) ==
              FAT32_ERR_INVAL);
    CHECK("format past end of device rejected",
          fat32_format(&dev, PART_START, dev.sector_count, NULL) ==
              FAT32_ERR_INVAL);
    CHECK("format bad label rejected",
          fat32_format(&dev, PART_START, PART_SECTORS, "BAD*LABEL") ==
              FAT32_ERR_NAME);
    CHECK("mount blank disk rejected",
          fat32_mount(&fs, &dev, PART_START) == FAT32_ERR_CORRUPT);

    rc = fat32_format(&dev, PART_START, PART_SECTORS, "TUSHI ESP");
    CHECK("format 64MiB at offset", rc == 0);
    rc = fat32_mount(&fs, &dev, PART_START);
    CHECK("mount formatted volume", rc == 0 && fs.mounted);
    CHECK("geometry: 1 sector/cluster, >=65525 clusters",
          fs.sectors_per_cluster == 1 && fs.cluster_count >= 65525 &&
          fs.num_fats == 2 && fs.root_cluster == 2);
    CHECK("FAT capacity covers every cluster",
          (uint64_t)fs.fat_size * 128u >= (uint64_t)fs.cluster_count + 2);
    CHECK("sizeof fat32_t is small (no malloc)",
          sizeof(fat32_t) < 2048);

    /* Nested directories created implicitly, multi-cluster file. */
    fill_pattern(big, 300000, 1);
    rc = fat32_write_file(&fs, "/EFI/BOOT/BOOTX64.EFI", big, 300000);
    CHECK("write /EFI/BOOT/BOOTX64.EFI 300000 bytes", rc == 0);
    memset(back, 0, 300000);
    rc = fat32_read_file(&fs, "/EFI/BOOT/BOOTX64.EFI", back, 300000, &len);
    CHECK("read back BOOTX64.EFI identical",
          rc == 0 && len == 300000 && check_pattern(back, 300000, 1));
    rc = fat32_file_size(&fs, "/efi/boot/bootx64.efi", &size);
    CHECK("lowercase path resolves, size correct",
          rc == 0 && size == 300000);

    /* Larger file, exact-cluster and off-by-one sizes. */
    fill_pattern(big, (1u << 20) + 123, 2);
    rc = fat32_write_file(&fs, "/KERNEL.ELF", big, (1u << 20) + 123);
    CHECK("write /KERNEL.ELF 1MiB+123", rc == 0);
    rc = fat32_read_file(&fs, "/KERNEL.ELF", back, 4u << 20, &len);
    CHECK("read back KERNEL.ELF identical",
          rc == 0 && len == (1u << 20) + 123 &&
          check_pattern(back, len, 2));
    fill_pattern(big, 512, 3);
    CHECK("write exact cluster size",
          fat32_write_file(&fs, "/EXACT.BIN", big, 512) == 0 &&
          fat32_read_file(&fs, "/EXACT.BIN", back, 512, &len) == 0 &&
          len == 512 && check_pattern(back, 512, 3));
    fill_pattern(big, 513, 4);
    CHECK("write cluster+1 size",
          fat32_write_file(&fs, "/PLUS1.BIN", big, 513) == 0 &&
          fat32_read_file(&fs, "/PLUS1.BIN", back, 513, &len) == 0 &&
          len == 513 && check_pattern(back, 513, 4));
    CHECK("write/read empty file",
          fat32_write_file(&fs, "/EMPTY.BIN", NULL, 0) == 0 &&
          fat32_file_size(&fs, "/EMPTY.BIN", &size) == 0 && size == 0 &&
          fat32_read_file(&fs, "/EMPTY.BIN", NULL, 0, &len) == 0 &&
          len == 0);

    /* Overwrite: smaller, then larger, content always the new one. */
    fill_pattern(big, 100, 5);
    CHECK("overwrite with smaller file",
          fat32_write_file(&fs, "/KERNEL.ELF", big, 100) == 0 &&
          fat32_read_file(&fs, "/KERNEL.ELF", back, 4u << 20, &len) == 0 &&
          len == 100 && check_pattern(back, 100, 5));
    fill_pattern(big, 200000, 6);
    CHECK("overwrite with larger file",
          fat32_write_file(&fs, "/KERNEL.ELF", big, 200000) == 0 &&
          fat32_read_file(&fs, "/KERNEL.ELF", back, 4u << 20, &len) == 0 &&
          len == 200000 && check_pattern(back, 200000, 6));

    /* Old clusters are freed: 20 overwrites of a 4 MiB file on a
     * 64 MiB volume only fit if nothing leaks. */
    fill_pattern(big, 4u << 20, 7);
    rc = 0;
    for (i = 0; i < 20 && rc == 0; i++)
        rc = fat32_write_file(&fs, "/BIG.BIN", big, 4u << 20);
    CHECK("20x overwrite 4MiB (no cluster leak)", rc == 0);
    rc = fat32_read_file(&fs, "/BIG.BIN", back, 4u << 20, &len);
    CHECK("BIG.BIN content intact after overwrites",
          rc == 0 && len == (4u << 20) && check_pattern(back, len, 7));

    /* Deep nesting. */
    fill_pattern(big, 4096, 8);
    CHECK("deep nested dirs created",
          fat32_write_file(&fs, "/A/B/C/D/DEEP.TXT", big, 4096) == 0 &&
          fat32_read_file(&fs, "/A/B/C/D/DEEP.TXT", back, 4096, &len) == 0 &&
          check_pattern(back, 4096, 8));

    /* Errors. */
    CHECK("read missing file NOENT",
          fat32_read_file(&fs, "/NOPE.ELF", back, 16, &len) ==
              FAT32_ERR_NOENT);
    CHECK("read missing dir NOENT",
          fat32_file_size(&fs, "/NOPE/KERNEL.ELF", &size) ==
              FAT32_ERR_NOENT);
    CHECK("read directory ISDIR",
          fat32_read_file(&fs, "/EFI", back, 16, &len) == FAT32_ERR_ISDIR);
    CHECK("write over directory ISDIR",
          fat32_write_file(&fs, "/EFI/BOOT", big, 10) == FAT32_ERR_ISDIR);
    CHECK("write under a file NOTDIR",
          fat32_write_file(&fs, "/KERNEL.ELF/X.BIN", big, 10) ==
              FAT32_ERR_NOTDIR);
    len = 0;
    CHECK("read buffer too small TOOSMALL + len_out",
          fat32_read_file(&fs, "/KERNEL.ELF", back, 10, &len) ==
              FAT32_ERR_TOOSMALL && len == 200000);
    CHECK("name too long rejected (KERNEL-PREV)",
          fat32_write_file(&fs, "/KERNEL-PREV.ELF", big, 10) ==
              FAT32_ERR_NAME);
    CHECK("extension too long rejected",
          fat32_write_file(&fs, "/A.BCDE", big, 10) == FAT32_ERR_NAME);
    CHECK("reserved DOS name rejected",
          fat32_write_file(&fs, "/CON", big, 10) == FAT32_ERR_NAME);
    CHECK("space in name rejected",
          fat32_write_file(&fs, "/MY FILE.BIN", big, 10) == FAT32_ERR_NAME);
    CHECK("relative path rejected",
          fat32_write_file(&fs, "KERNEL.ELF", big, 10) == FAT32_ERR_INVAL);
    CHECK("double slash rejected",
          fat32_write_file(&fs, "//KERNEL.ELF", big, 10) ==
              FAT32_ERR_INVAL);
    CHECK("trailing slash rejected",
          fat32_write_file(&fs, "/KERNEL.ELF/", big, 10) ==
              FAT32_ERR_INVAL);
    CHECK("dotdot rejected",
          fat32_write_file(&fs, "/EFI/../KERNEL.ELF", big, 10) ==
              FAT32_ERR_NAME);
    CHECK("root write ISDIR",
          fat32_write_file(&fs, "/", big, 10) == FAT32_ERR_ISDIR);

    /* Persistence across remount, both FATs identical. */
    {
        fat32_t fs2;
        uint32_t fat1 = PART_START + fs.fat_start;
        uint32_t fat2 = fat1 + fs.fat_size;
        CHECK("both FAT copies identical",
              memcmp(ram.data + (uint64_t)fat1 * 512u,
                     ram.data + (uint64_t)fat2 * 512u,
                     (size_t)fs.fat_size * 512u) == 0);
        CHECK("backup boot sector identical",
              memcmp(ram.data + (uint64_t)PART_START * 512u,
                     ram.data + (uint64_t)(PART_START + 6) * 512u,
                     512) == 0);
        rc = fat32_mount(&fs2, &dev, PART_START);
        CHECK("remount", rc == 0);
        rc = fat32_read_file(&fs2, "/EFI/BOOT/BOOTX64.EFI", back,
                             300000, &len);
        CHECK("file survives remount",
              rc == 0 && len == 300000 && check_pattern(back, 300000, 1));
        CHECK("flush counted on device", ram.flushes > 0);
    }

    /* Corruption is reported, not silently accepted. */
    ram.data[(uint64_t)PART_START * 512u + 510] = 0;
    {
        fat32_t fs3;
        CHECK("corrupt boot signature rejected",
              fat32_mount(&fs3, &dev, PART_START) == FAT32_ERR_CORRUPT);
    }

    free(big);
    free(back);
    free(ram.data);
}

int main(void)
{
    test_sha256();
    test_hmac();
    test_update_pkg();
    test_fat32();
    printf("%d PASS, %d FAIL\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
