/* Host tests for fs/gpt.c parser on a RAM disk with a hand-built
 * GPT (same layout apps/installer.c writes). */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "gpt.h"

static int passed, failed;
#define CHECK(cond, name) do { \
    if (cond) { passed++; } else { failed++; \
        printf("FAIL %s line %d\n", name, __LINE__); } } while (0)

#define SECTORS 262144u /* 128 MiB */
static uint8_t *disk;
static int ram_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    (void)ctx;
    if (lba > SECTORS || count > SECTORS - lba)
        return BLOCK_ERR_RANGE;
    memcpy(buf, disk + lba * 512, (size_t)count * 512);
    return 0;
}
static int ram_write(void *ctx, uint64_t lba, uint32_t count,
                     const void *buf)
{
    (void)ctx;
    if (lba > SECTORS || count > SECTORS - lba)
        return BLOCK_ERR_RANGE;
    memcpy(disk + lba * 512, buf, (size_t)count * 512);
    return 0;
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

static void build_gpt(void)
{
    memset(disk, 0, (size_t)SECTORS * 512);
    uint8_t *entries = disk + 2 * 512;
    memcpy(entries, GPT_TYPE_ESP, 16);
    put64(entries + 32, 2048);
    put64(entries + 40, 2048 + 81920 - 1);
    memcpy(entries + 128, GPT_TYPE_TUSHIFS, 16);
    put64(entries + 128 + 32, 2048 + 81920);
    put64(entries + 128 + 40, SECTORS - 34);
    uint8_t *hdr = disk + 512;
    memcpy(hdr, "EFI PART", 8);
    put32(hdr + 8, 0x00010000);
    put32(hdr + 12, 92);
    put64(hdr + 24, 1);
    put64(hdr + 32, SECTORS - 1);
    put64(hdr + 40, 34);
    put64(hdr + 48, SECTORS - 34);
    put64(hdr + 72, 2);
    put32(hdr + 80, 128);
    put32(hdr + 84, 128);
    put32(hdr + 88, gpt_crc32(entries, 128 * 128));
    put32(hdr + 16, gpt_crc32(hdr, 92));
}

int main(void)
{
    disk = calloc(SECTORS, 512);
    blockdev_t dev = {NULL, SECTORS, ram_read, ram_write, NULL};
    gpt_part_t parts[16], found;

    CHECK(gpt_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u,
          "crc32 known vector");

    build_gpt();
    int n = gpt_parse(&dev, parts, 16);
    CHECK(n == 2, "parse count");
    CHECK(gpt_find(parts, n, GPT_TYPE_ESP, &found) == 0 &&
          found.first_lba == 2048, "find esp");
    CHECK(gpt_find(parts, n, GPT_TYPE_TUSHIFS, &found) == 0 &&
          found.first_lba == 2048 + 81920, "find root");

    /* Corrupt an entry byte: entries CRC must reject. */
    disk[2 * 512 + 40] ^= 0xFF;
    CHECK(gpt_parse(&dev, parts, 16) == -2, "entries crc rejected");
    build_gpt();
    /* Corrupt header field: header CRC must reject. */
    disk[512 + 40] ^= 0xFF;
    CHECK(gpt_parse(&dev, parts, 16) == -2, "header crc rejected");
    build_gpt();
    /* No GPT signature: not GPT (whole-disk legacy path). */
    memset(disk + 512, 0, 512);
    CHECK(gpt_parse(&dev, parts, 16) == -1, "no gpt");
    /* Partition beyond disk with valid CRCs: bounds rejected. */
    build_gpt();
    uint8_t *entries = disk + 2 * 512;
    put64(entries + 128 + 40, SECTORS + 100);
    uint8_t *hdr = disk + 512;
    put32(hdr + 88, gpt_crc32(entries, 128 * 128));
    put32(hdr + 16, 0);
    put32(hdr + 16, gpt_crc32(hdr, 92));
    CHECK(gpt_parse(&dev, parts, 16) == -2, "bounds rejected");

    /* Overlapping partitions with valid CRCs: rejected (review
     * M9/M10 regression: ESP overlapping root). */
    build_gpt();
    entries = disk + 2 * 512;
    put64(entries + 128 + 32, 4096); /* root starts inside ESP */
    hdr = disk + 512;
    put32(hdr + 88, gpt_crc32(entries, 128 * 128));
    put32(hdr + 16, 0);
    put32(hdr + 16, gpt_crc32(hdr, 92));
    CHECK(gpt_parse(&dev, parts, 16) == -2, "overlap rejected");

    printf("GPT-TESTS PASS=%d FAIL=%d SKIP=0\n", passed, failed);
    return failed ? 1 : 0;
}
