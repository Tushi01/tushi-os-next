/* Host tests for TushiFS v1 (fs/tushifs.c) on an in-memory RAM disk.
 * Standalone main; build e.g.:
 *   gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *       -I<dir-with-block.h> -Ifs tests/host/test_tushifs.c fs/tushifs.c \
 *       -o /tmp/test_tushifs && /tmp/test_tushifs
 * (block.h is drivers/block.h in the kernel build.)
 * Prints PASS/FAIL counts; exit code is non-zero if anything failed. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tushifs.h"
#include "path_resolve.h"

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
    long writes;   /* write calls since arming */
    long fail_at;  /* fail the write with this index, -1 = never */
} ramdisk_t;

static int ram_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    ramdisk_t *r = (ramdisk_t *)ctx;
    if (lba + count > r->sectors)
        return -1;
    memcpy(buf, r->data + lba * 512u, (size_t)count * 512u);
    return 0;
}

static int ram_write(void *ctx, uint64_t lba, uint32_t count, const void *buf)
{
    ramdisk_t *r = (ramdisk_t *)ctx;
    if (r->fail_at >= 0 && r->writes++ == r->fail_at)
        return -1; /* fault injection (rename crash windows) */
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
    r->writes = 0;
    r->fail_at = -1;
    dev.ctx = r;
    dev.sector_count = r->sectors;
    dev.read = ram_read;
    dev.write = ram_write;
    dev.flush = ram_flush;
    return dev;
}

static uint8_t pattern_byte(uint64_t i)
{
    return (uint8_t)(((i * 131u) ^ (i >> 8) ^ 0x5Au) & 0xFFu);
}

static void fill_pattern(uint8_t *buf, uint64_t off, uint64_t len)
{
    uint64_t i;
    for (i = 0; i < len; i++)
        buf[i] = pattern_byte(off + i);
}

static int check_pattern(const uint8_t *buf, uint64_t off, uint64_t len)
{
    uint64_t i;
    for (i = 0; i < len; i++)
        if (buf[i] != pattern_byte(off + i))
            return 0;
    return 1;
}

static int all_zero(const uint8_t *buf, uint64_t len)
{
    uint64_t i;
    for (i = 0; i < len; i++)
        if (buf[i])
            return 0;
    return 1;
}

/* ---- list collector ---- */

typedef struct {
    int count;
    int stop_after; /* if >0, return 7 once count reaches it */
    char names[16][64];
    int is_dir[16];
    uint64_t sizes[16];
} listing_t;

static int list_cb(void *ctx, const char *name, int is_dir, uint64_t size)
{
    listing_t *l = (listing_t *)ctx;
    if (l->count < 16) {
        snprintf(l->names[l->count], sizeof(l->names[0]), "%s", name);
        l->is_dir[l->count] = is_dir;
        l->sizes[l->count] = size;
    }
    l->count++;
    if (l->stop_after && l->count >= l->stop_after)
        return 7;
    return 0;
}

static int listing_has(const listing_t *l, const char *name, int is_dir)
{
    int i;
    for (i = 0; i < l->count && i < 16; i++)
        if (strcmp(l->names[i], name) == 0 && l->is_dir[i] == is_dir)
            return 1;
    return 0;
}

static tushifs_t fs;
static tushifs_t fs2;

/* Fake realtime clock for the timestamp section. */
static tushifs_time_t fake_now;
static void fake_clock(void *ctx, tushifs_time_t *out)
{
    (void)ctx;
    *out = fake_now;
}
static int time_eq(tushifs_time_t t, int64_t sec, uint32_t nsec)
{
    return t.sec == sec && t.nsec == nsec;
}

int main(void)
{
    ramdisk_t ram;
    blockdev_t dev = make_dev(&ram, 16u * 1024u * 1024u);
    tushifs_stat_t st;
    uint64_t n = 0, free_before;
    char small[64];

    /* CRC32 known vector. */
    CHECK("crc32 vector", tushifs_crc32("123456789", 9) == 0xCBF43926u);
    CHECK("crc32 empty", tushifs_crc32("", 0) == 0);

    /* Virgin disk mounts as BLANK, garbage as CORRUPT. */
    CHECK("blank disk", tushifs_mount(&fs, &dev) == TUSHIFS_ERR_BLANK);
    memset(ram.data, 0xA5, 4096);
    CHECK("garbage disk", tushifs_mount(&fs, &dev) == TUSHIFS_ERR_CORRUPT);
    memset(ram.data, 0, 4096);

    /* Format + mount. */
    CHECK("format", tushifs_format(&dev) == 0);
    CHECK("mount", tushifs_mount(&fs, &dev) == 0);
    CHECK("free == total after format",
          tushifs_free_blocks(&fs) == tushifs_total_blocks(&fs)
          && tushifs_total_blocks(&fs) > 0);
    CHECK("stat root", tushifs_stat(&fs, "/", &st) == 0 && st.is_dir
          && st.inode == 1 && st.size == 0 && st.perms == 0755);

    /* statfs inode accounting (SWARM2 track E): after format
     * only the null inode + root are used. */
    {
        uint64_t itotal = 0, ifree = 0;
        CHECK("inode counts after format",
              tushifs_inode_counts(&fs, &itotal, &ifree) == 0 &&
              itotal > 0 && ifree == itotal - 2);
        CHECK("inode counts create consumes one",
              tushifs_create(&fs, "/counted.txt", 0) == 0 &&
              tushifs_inode_counts(&fs, &itotal, &ifree) == 0 &&
              ifree == itotal - 3);
        CHECK("inode counts unlink frees one",
              tushifs_unlink(&fs, "/counted.txt") == 0 &&
              tushifs_inode_counts(&fs, &itotal, &ifree) == 0 &&
              ifree == itotal - 2);
    }

    /* Small file create/write/read. */
    CHECK("create file", tushifs_create(&fs, "/hello.txt", 0) == 0);
    CHECK("create duplicate", tushifs_create(&fs, "/hello.txt", 0)
          == TUSHIFS_ERR_EXIST);
    CHECK("write small", tushifs_write(&fs, "/hello.txt", 0,
          "ciao tushi", 10, &n) == 0 && n == 10);
    memset(small, 0, sizeof(small));
    CHECK("read small", tushifs_read(&fs, "/hello.txt", 0, small,
          sizeof(small), &n) == 0 && n == 10
          && memcmp(small, "ciao tushi", 10) == 0);
    CHECK("stat file", tushifs_stat(&fs, "/hello.txt", &st) == 0
          && !st.is_dir && st.size == 10 && st.perms == 0644
          && st.inode > 1);
    CHECK("read past EOF", tushifs_read(&fs, "/hello.txt", 100, small,
          10, &n) == 0 && n == 0);
    CHECK("flush called on mutation", ram.flushes > 0);

    /* Error paths. */
    CHECK("stat missing", tushifs_stat(&fs, "/nope", &st)
          == TUSHIFS_ERR_NOENT);
    CHECK("read missing", tushifs_read(&fs, "/nope", 0, small, 1, &n)
          == TUSHIFS_ERR_NOENT);
    CHECK("create in missing dir", tushifs_create(&fs, "/nope/x", 0)
          == TUSHIFS_ERR_NOENT);
    CHECK("create under file", tushifs_create(&fs, "/hello.txt/x", 0)
          == TUSHIFS_ERR_NOTDIR);
    CHECK("create dir", tushifs_create(&fs, "/dir1", 1) == 0);
    CHECK("write to dir", tushifs_write(&fs, "/dir1", 0, "x", 1, &n)
          == TUSHIFS_ERR_ISDIR);
    CHECK("read dir", tushifs_read(&fs, "/dir1", 0, small, 1, &n)
          == TUSHIFS_ERR_ISDIR);
    {
        listing_t l;
        memset(&l, 0, sizeof(l));
        CHECK("list file", tushifs_list(&fs, "/hello.txt", list_cb, &l)
              == TUSHIFS_ERR_NOTDIR);
    }

    /* Nested directories + list. */
    CHECK("mkdir /a", tushifs_create(&fs, "/a", 1) == 0);
    CHECK("mkdir /a/b", tushifs_create(&fs, "/a/b", 1) == 0);
    CHECK("create deep file", tushifs_create(&fs, "/a/b/deep.txt", 0) == 0);
    CHECK("write deep file", tushifs_write(&fs, "/a/b/deep.txt", 0,
          "profondo", 8, &n) == 0 && n == 8);
    {
        listing_t l;
        memset(&l, 0, sizeof(l));
        CHECK("list root", tushifs_list(&fs, "/", list_cb, &l) == 0
              && l.count == 3 && listing_has(&l, "hello.txt", 0)
              && listing_has(&l, "dir1", 1) && listing_has(&l, "a", 1));
        memset(&l, 0, sizeof(l));
        CHECK("list /a", tushifs_list(&fs, "/a", list_cb, &l) == 0
              && l.count == 1 && listing_has(&l, "b", 1));
        memset(&l, 0, sizeof(l));
        l.stop_after = 1;
        CHECK("list early stop", tushifs_list(&fs, "/", list_cb, &l) == 7
              && l.count == 1);
    }
    CHECK("unlink non-empty dir", tushifs_unlink(&fs, "/a")
          == TUSHIFS_ERR_NOTEMPTY);
    CHECK("unlink root", tushifs_unlink(&fs, "/") == TUSHIFS_ERR_INVAL);

    /* Big file through the indirect block: 200 KiB, byte-exact. */
    {
        uint64_t big = 200u * 1024u;
        uint8_t *wbuf = (uint8_t *)malloc((size_t)big);
        uint8_t *rbuf = (uint8_t *)malloc((size_t)big);
        fill_pattern(wbuf, 0, big);
        CHECK("create big", tushifs_create(&fs, "/big.bin", 0) == 0);
        CHECK("write big", tushifs_write(&fs, "/big.bin", 0, wbuf, big, &n)
              == 0 && n == big);
        memset(rbuf, 0, (size_t)big);
        CHECK("read big byte-exact",
              tushifs_read(&fs, "/big.bin", 0, rbuf, big, &n) == 0
              && n == big && check_pattern(rbuf, 0, big));
        memset(rbuf, 0, 8192);
        CHECK("read big at offset",
              tushifs_read(&fs, "/big.bin", 123456, rbuf, 8192, &n) == 0
              && n == 8192 && check_pattern(rbuf, 123456, 8192));
        free(wbuf);
        free(rbuf);
    }

    /* Unlink frees every block. */
    free_before = tushifs_free_blocks(&fs);
    {
        uint8_t *wbuf = (uint8_t *)malloc(100u * 1024u);
        fill_pattern(wbuf, 0, 100u * 1024u);
        CHECK("create temp", tushifs_create(&fs, "/temp.bin", 0) == 0);
        CHECK("write temp", tushifs_write(&fs, "/temp.bin", 0, wbuf,
              100u * 1024u, &n) == 0 && n == 100u * 1024u);
        free(wbuf);
    }
    CHECK("blocks consumed", tushifs_free_blocks(&fs) < free_before);
    CHECK("unlink temp", tushifs_unlink(&fs, "/temp.bin") == 0);
    CHECK("unlink frees blocks",
          tushifs_free_blocks(&fs) == free_before);
    CHECK("temp gone", tushifs_stat(&fs, "/temp.bin", &st)
          == TUSHIFS_ERR_NOENT);

    /* Truncate down and up (zero-fill, no stale data). */
    free_before = tushifs_free_blocks(&fs);
    {
        uint8_t *buf = (uint8_t *)malloc(20000);
        fill_pattern(buf, 0, 10000);
        CHECK("create trunc", tushifs_create(&fs, "/trunc.bin", 0) == 0);
        CHECK("write trunc", tushifs_write(&fs, "/trunc.bin", 0, buf,
              10000, &n) == 0 && n == 10000);
        CHECK("truncate down", tushifs_truncate(&fs, "/trunc.bin", 3000)
              == 0);
        CHECK("size after truncate down",
              tushifs_stat(&fs, "/trunc.bin", &st) == 0 && st.size == 3000);
        memset(buf, 0xFF, 20000);
        CHECK("read after truncate down",
              tushifs_read(&fs, "/trunc.bin", 0, buf, 20000, &n) == 0
              && n == 3000 && check_pattern(buf, 0, 3000));
        CHECK("truncate up", tushifs_truncate(&fs, "/trunc.bin", 20000)
              == 0);
        memset(buf, 0xFF, 20000);
        CHECK("truncate up zero-fills",
              tushifs_read(&fs, "/trunc.bin", 0, buf, 20000, &n) == 0
              && n == 20000 && check_pattern(buf, 0, 3000)
              && all_zero(buf + 3000, 17000));
        CHECK("truncate to zero", tushifs_truncate(&fs, "/trunc.bin", 0)
              == 0);
        CHECK("truncate frees blocks",
              tushifs_free_blocks(&fs) == free_before);
        CHECK("unlink trunc", tushifs_unlink(&fs, "/trunc.bin") == 0);
        free(buf);
    }

    /* Sparse write with a hole (past the direct blocks). */
    {
        uint8_t *buf = (uint8_t *)malloc(100004);
        CHECK("create sparse", tushifs_create(&fs, "/sparse.bin", 0) == 0);
        CHECK("write sparse tail", tushifs_write(&fs, "/sparse.bin",
              100000, "fine", 4, &n) == 0 && n == 4);
        CHECK("sparse size", tushifs_stat(&fs, "/sparse.bin", &st) == 0
              && st.size == 100004);
        memset(buf, 0xFF, 100004);
        CHECK("sparse hole reads zero",
              tushifs_read(&fs, "/sparse.bin", 0, buf, 100004, &n) == 0
              && n == 100004 && all_zero(buf, 100000)
              && memcmp(buf + 100000, "fine", 4) == 0);
        CHECK("unlink sparse", tushifs_unlink(&fs, "/sparse.bin") == 0);
        free(buf);
    }

    /* Name and path validation. */
    {
        char path[64];
        path[0] = '/';
        memset(path + 1, 'x', 49);
        path[50] = '\0';
        CHECK("name too long", tushifs_create(&fs, path, 0)
              == TUSHIFS_ERR_NAMETOOLONG);
        path[49] = '\0'; /* 48-char name */
        CHECK("48-char name ok", tushifs_create(&fs, path, 0) == 0);
        CHECK("48-char name unlink", tushifs_unlink(&fs, path) == 0);
    }
    CHECK("dot component", tushifs_stat(&fs, "/a/./b", &st)
          == TUSHIFS_ERR_INVAL);
    CHECK("dotdot component", tushifs_stat(&fs, "/a/../a", &st)
          == TUSHIFS_ERR_INVAL);
    CHECK("relative path", tushifs_stat(&fs, "hello.txt", &st)
          == TUSHIFS_ERR_INVAL);
    CHECK("trailing slash", tushifs_stat(&fs, "/a/", &st)
          == TUSHIFS_ERR_INVAL);
    CHECK("empty component", tushifs_stat(&fs, "//a", &st)
          == TUSHIFS_ERR_INVAL);

    /* Max file size edge: write at/past the cap is a partial NOSPC. */
    free_before = tushifs_free_blocks(&fs);
    CHECK("create maxfile", tushifs_create(&fs, "/max.bin", 0) == 0);
    CHECK("truncate to max",
          tushifs_truncate(&fs, "/max.bin", TUSHIFS_MAX_FILE) == 0);
    CHECK("write at max", tushifs_write(&fs, "/max.bin",
          TUSHIFS_MAX_FILE, "x", 1, &n) == TUSHIFS_ERR_NOSPC && n == 0);
    CHECK("write straddling max", tushifs_write(&fs, "/max.bin",
          TUSHIFS_MAX_FILE - 2, "abcd", 4, &n) == TUSHIFS_ERR_NOSPC
          && n == 2);
    memset(small, 0, sizeof(small));
    CHECK("read max tail", tushifs_read(&fs, "/max.bin",
          TUSHIFS_MAX_FILE - 2, small, 2, &n) == 0 && n == 2
          && memcmp(small, "ab", 2) == 0);
    CHECK("unlink maxfile", tushifs_unlink(&fs, "/max.bin") == 0);
    CHECK("maxfile blocks freed",
          tushifs_free_blocks(&fs) == free_before);

    /* Remount persistence on the same RAM disk. */
    CHECK("remount", tushifs_mount(&fs2, &dev) == 0);
    memset(small, 0, sizeof(small));
    CHECK("persist hello", tushifs_read(&fs2, "/hello.txt", 0, small,
          10, &n) == 0 && n == 10 && memcmp(small, "ciao tushi", 10) == 0);
    {
        uint8_t *rbuf = (uint8_t *)malloc(200u * 1024u);
        CHECK("persist big byte-exact",
              tushifs_read(&fs2, "/big.bin", 0, rbuf, 200u * 1024u, &n) == 0
              && n == 200u * 1024u && check_pattern(rbuf, 0, 200u * 1024u));
        free(rbuf);
    }
    CHECK("persist free count",
          tushifs_free_blocks(&fs2) == tushifs_free_blocks(&fs));
    free(ram.data);

    /* Corruption: flipped superblock byte, flipped magic, flipped
     * root-inode byte all mount as CORRUPT, never crash. */
    {
        ramdisk_t r2;
        blockdev_t d2 = make_dev(&r2, 1024u * 1024u);
        CHECK("format 1MiB", tushifs_format(&d2) == 0);
        r2.data[200] ^= 0x01u; /* reserved superblock byte */
        CHECK("corrupt superblock byte",
              tushifs_mount(&fs2, &d2) == TUSHIFS_ERR_CORRUPT);
        CHECK("reformat 1MiB", tushifs_format(&d2) == 0);
        r2.data[0] ^= 0x01u; /* magic */
        CHECK("corrupt magic",
              tushifs_mount(&fs2, &d2) == TUSHIFS_ERR_CORRUPT);
        CHECK("reformat 1MiB again", tushifs_format(&d2) == 0);
        /* Root inode: inode table starts at block 2 on 1 MiB
         * (bitmap 1 block), root is slot 1, perms at +2. */
        r2.data[2 * 4096 + 128 + 2] ^= 0x01u;
        CHECK("corrupt root inode",
              tushifs_mount(&fs2, &d2) == TUSHIFS_ERR_CORRUPT);
        free(r2.data);
    }

    /* Disk full on 1 MiB: clean partial NOSPC, fs stays readable. */
    {
        ramdisk_t r3;
        blockdev_t d3 = make_dev(&r3, 1024u * 1024u);
        uint8_t *chunk = (uint8_t *)malloc(65536);
        uint8_t *rbuf = (uint8_t *)malloc(65536);
        uint64_t total_written = 0;
        int rc = 0;
        CHECK("format full-disk", tushifs_format(&d3) == 0);
        CHECK("mount full-disk", tushifs_mount(&fs2, &d3) == 0);
        CHECK("1MiB geometry", tushifs_total_blocks(&fs2) == 252);
        CHECK("create on small disk", tushifs_create(&fs2, "/big", 0) == 0);
        while (rc == 0) {
            fill_pattern(chunk, total_written, 65536);
            rc = tushifs_write(&fs2, "/big", total_written, chunk,
                               65536, &n);
            total_written += n;
            if (rc == 0 && n != 65536)
                break;
        }
        CHECK("disk full is NOSPC", rc == TUSHIFS_ERR_NOSPC);
        CHECK("partial write reported", n > 0 && n < 65536);
        CHECK("no free blocks left", tushifs_free_blocks(&fs2) == 0);
        CHECK("size matches written",
              tushifs_stat(&fs2, "/big", &st) == 0
              && st.size == total_written);
        memset(rbuf, 0, 65536);
        CHECK("full disk still readable (head)",
              tushifs_read(&fs2, "/big", 0, rbuf, 65536, &n) == 0
              && n == 65536 && check_pattern(rbuf, 0, 65536));
        memset(rbuf, 0, 4096);
        CHECK("full disk still readable (tail)",
              tushifs_read(&fs2, "/big", total_written - 4096, rbuf,
                           4096, &n) == 0 && n == 4096
              && check_pattern(rbuf, total_written - 4096, 4096));
        {
            listing_t l;
            memset(&l, 0, sizeof(l));
            CHECK("full disk listable",
                  tushifs_list(&fs2, "/", list_cb, &l) == 0
                  && l.count == 1 && listing_has(&l, "big", 0));
        }
        CHECK("create on full disk (inode only)",
              tushifs_create(&fs2, "/second", 0) == 0);
        CHECK("write on full disk",
              tushifs_write(&fs2, "/second", 0, "x", 1, &n)
              == TUSHIFS_ERR_NOSPC && n == 0);
        CHECK("unlink big on full disk", tushifs_unlink(&fs2, "/big") == 0);
        CHECK("space recovered", tushifs_free_blocks(&fs2) > 200);
        CHECK("write after recovery",
              tushifs_write(&fs2, "/second", 0, "ok", 2, &n) == 0
              && n == 2);
        free(chunk);
        free(rbuf);
        free(r3.data);
    }

    /* Out-of-range device sizes are rejected by format before any IO. */
    {
        ramdisk_t r4;
        blockdev_t d4 = make_dev(&r4, 512u * 1024u);
        CHECK("format too small", tushifs_format(&d4) == TUSHIFS_ERR_INVAL);
        d4.sector_count = 512u * 1024u * 1024u / 512u; /* claim 512 MiB */
        CHECK("format too big", tushifs_format(&d4) == TUSHIFS_ERR_INVAL);
        free(r4.data);
    }

    /* ---- adversarial-review regressions (M4) ---- */
    {
        /* Zeroed block 0 but data after it: NOT blank. */
        ramdisk_t r5;
        blockdev_t d5 = make_dev(&r5, 4u * 1024u * 1024u);
        memset(r5.data + 4096, 0xA5, 4096);
        tushifs_t fs5;
        CHECK("zero-superblock-with-data not blank",
              tushifs_mount(&fs5, &d5) == TUSHIFS_ERR_CORRUPT);
        memset(r5.data, 0, 4u * 1024u * 1024u);
        CHECK("fully zero disk is blank",
              tushifs_mount(&fs5, &d5) == TUSHIFS_ERR_BLANK);
        free(r5.data);
    }
    {
        /* Zeroed bitmap with live files: mount refused. */
        ramdisk_t r6;
        blockdev_t d6 = make_dev(&r6, 4u * 1024u * 1024u);
        tushifs_t fs6;
        uint64_t n = 0;
        CHECK("fsck setup format", tushifs_format(&d6) == 0);
        CHECK("fsck setup mount", tushifs_mount(&fs6, &d6) == 0);
        CHECK("fsck setup create", tushifs_create(&fs6, "/victim", 0) == 0);
        CHECK("fsck setup write",
              tushifs_write(&fs6, "/victim", 0, "data", 4, &n) == 0);
        memset(r6.data + 4096, 0, 4096); /* bitmap block = block 1 */
        tushifs_t fs6b;
        CHECK("zeroed bitmap refused at mount",
              tushifs_mount(&fs6b, &d6) == TUSHIFS_ERR_CORRUPT);
        free(r6.data);
    }
    {
        /* Indirect-block leak on ENOSPC: fill to 1 free block, then
         * sparse write into indirect range must fail without
         * consuming the last block. */
        ramdisk_t r7;
        blockdev_t d7 = make_dev(&r7, 1024u * 1024u);
        tushifs_t fs7;
        uint64_t n = 0;
        static uint8_t blk[4096];
        memset(blk, 0x5a, sizeof(blk));
        CHECK("enospc setup format", tushifs_format(&d7) == 0);
        CHECK("enospc setup mount", tushifs_mount(&fs7, &d7) == 0);
        CHECK("enospc create filler", tushifs_create(&fs7, "/fill", 0) == 0);
        uint64_t off = 0;
        while (tushifs_free_blocks(&fs7) > 1) {
            if (tushifs_write(&fs7, "/fill", off, blk, 4096, &n) != 0)
                break;
            off += 4096;
        }
        CHECK("enospc one block free", tushifs_free_blocks(&fs7) == 1);
        CHECK("enospc create sparse", tushifs_create(&fs7, "/sparse", 0) == 0);
        int rc7 = tushifs_write(&fs7, "/sparse", 12u * 4096u, "x", 1, &n);
        CHECK("sparse write NOSPC", rc7 == TUSHIFS_ERR_NOSPC);
        CHECK("indirect block not leaked",
              tushifs_free_blocks(&fs7) == 1);
        CHECK("direct write still fits",
              tushifs_write(&fs7, "/sparse", 0, blk, 4096, &n) == 0
              && n == 4096);
        free(r7.data);
    }

    {
        /* M12: path resolution (pure logic, exact kernel header). */
        char out[128];
        CHECK("path absolute",
              tushi_path_resolve("/home", "/etc/motd", out, 128) == 0 &&
              strcmp(out, "/etc/motd") == 0);
        CHECK("path relative",
              tushi_path_resolve("/home/m12", "f1", out, 128) == 0 &&
              strcmp(out, "/home/m12/f1") == 0);
        CHECK("path dotdot",
              tushi_path_resolve("/home/m12", "../other/./f", out,
                                 128) == 0 &&
              strcmp(out, "/home/other/f") == 0);
        CHECK("path dotdot clamp root",
              tushi_path_resolve("/home", "../../etc", out, 128) == 0 &&
              strcmp(out, "/etc") == 0);
        CHECK("path slashes",
              tushi_path_resolve("/", "//a///b//", out, 128) == 0 &&
              strcmp(out, "/a/b") == 0);
        CHECK("path root",
              tushi_path_resolve("/home", "/", out, 128) == 0 &&
              strcmp(out, "/") == 0);
        CHECK("path empty invalid",
              tushi_path_resolve("/home", "", out, 128) != 0);
        CHECK("path too long",
              tushi_path_resolve("/home", "abcdefghij", out, 8) != 0);
    }
    {
        /* M12: rename semantics + sync. */
        ramdisk_t r8;
        blockdev_t d8 = make_dev(&r8, 4u * 1024u * 1024u);
        tushifs_t fs8;
        tushifs_stat_t st8;
        uint64_t n8 = 0;
        char buf8[16];
        CHECK("rename setup format", tushifs_format(&d8) == 0);
        CHECK("rename setup mount", tushifs_mount(&fs8, &d8) == 0);
        CHECK("rename create dir",
              tushifs_create(&fs8, "/d", 1) == 0);
        CHECK("rename create file",
              tushifs_create(&fs8, "/d/a", 0) == 0);
        CHECK("rename write",
              tushifs_write(&fs8, "/d/a", 0, "data", 4, &n8) == 0);
        CHECK("rename same dir",
              tushifs_rename(&fs8, "/d/a", "/d/b") == 0);
        CHECK("rename old gone",
              tushifs_stat(&fs8, "/d/a", &st8) == TUSHIFS_ERR_NOENT);
        CHECK("rename content kept",
              tushifs_read(&fs8, "/d/b", 0, buf8, 4, &n8) == 0 &&
              n8 == 4 && memcmp(buf8, "data", 4) == 0);
        CHECK("rename cross dir",
              tushifs_rename(&fs8, "/d/b", "/c") == 0);
        CHECK("rename replace file setup",
              tushifs_create(&fs8, "/e", 0) == 0 &&
              tushifs_write(&fs8, "/e", 0, "new!", 4, &n8) == 0);
        CHECK("rename replace file",
              tushifs_rename(&fs8, "/e", "/c") == 0 &&
              tushifs_read(&fs8, "/c", 0, buf8, 4, &n8) == 0 &&
              memcmp(buf8, "new!", 4) == 0);
        CHECK("rename file onto dir",
              tushifs_rename(&fs8, "/c", "/d") == TUSHIFS_ERR_ISDIR);
        CHECK("rename dir onto file",
              tushifs_rename(&fs8, "/d", "/c") == TUSHIFS_ERR_NOTDIR);
        CHECK("rename dir into subtree",
              tushifs_rename(&fs8, "/d", "/d/sub") == TUSHIFS_ERR_INVAL);
        CHECK("rename missing",
              tushifs_rename(&fs8, "/nope", "/x") == TUSHIFS_ERR_NOENT);
        CHECK("rename same path ok",
              tushifs_rename(&fs8, "/c", "/c") == 0);
        CHECK("rename empty dir replace setup",
              tushifs_create(&fs8, "/d2", 1) == 0);
        CHECK("rename empty dir replace",
              tushifs_rename(&fs8, "/d", "/d2") == 0);
        CHECK("sync flushes", tushifs_sync(&fs8) == 0 &&
              r8.flushes > 0);
        /* Persistence: remount and see the renamed tree. */
        tushifs_t fs8b;
        CHECK("rename remount", tushifs_mount(&fs8b, &d8) == 0);
        CHECK("rename persisted",
              tushifs_stat(&fs8b, "/c", &st8) == 0 &&
              tushifs_stat(&fs8b, "/d2", &st8) == 0 && st8.is_dir);
        free(r8.data);
    }

    {
        /* Review M3: rename replace fault injection. Fail each
         * write of the rename in turn; after remount the
         * destination must exist with either the old or the
         * new content, the source must exist whenever the
         * destination is still old, and the fs must mount.
         * (Both-names / leaked-inode windows are declared.) */
        for (long k = 0; k < 14; k++) {
            ramdisk_t r9;
            blockdev_t d9 = make_dev(&r9, 4u * 1024u * 1024u);
            tushifs_t fs9, fs9b;
            tushifs_stat_t st9;
            uint64_t n9 = 0;
            char buf9[8] = {0};
            int setup = tushifs_format(&d9) == 0 &&
                        tushifs_mount(&fs9, &d9) == 0 &&
                        tushifs_create(&fs9, "/src", 0) == 0 &&
                        tushifs_write(&fs9, "/src", 0, "new!", 4,
                                      &n9) == 0 &&
                        tushifs_create(&fs9, "/dst", 0) == 0 &&
                        tushifs_write(&fs9, "/dst", 8192, "old!",
                                      4, &n9) == 0;
            CHECK("rename fault setup", setup);
            r9.writes = 0;
            r9.fail_at = k;
            (void)tushifs_rename(&fs9, "/src", "/dst");
            r9.fail_at = -1;
            int mounted = tushifs_mount(&fs9b, &d9) == 0;
            CHECK("rename fault remounts", mounted);
            int dst_ok = mounted &&
                         tushifs_stat(&fs9b, "/dst", &st9) == 0;
            CHECK("rename fault dst exists", dst_ok);
            int is_new = 0, is_old = 0;
            if (dst_ok) {
                if (tushifs_read(&fs9b, "/dst", 0, buf9, 4,
                                 &n9) == 0 &&
                    n9 == 4 && memcmp(buf9, "new!", 4) == 0)
                    is_new = 1;
                memset(buf9, 0, sizeof(buf9));
                if (tushifs_read(&fs9b, "/dst", 8192, buf9, 4,
                                 &n9) == 0 &&
                    n9 == 4 && memcmp(buf9, "old!", 4) == 0)
                    is_old = 1;
            }
            CHECK("rename fault dst old-or-new", is_new || is_old);
            if (is_old && !is_new)
                CHECK("rename fault src kept when dst old",
                      tushifs_stat(&fs9b, "/src", &st9) == 0);
            free(r9.data);
        }
    }
    {
        /* Review M3: NOSPC pre-check. A full directory (64
         * entries, one block) on a full fs: rename to a new
         * name in it fails NOSPC with the source intact, while
         * rename replacing an existing entry succeeds in
         * place despite zero free blocks. */
        ramdisk_t r10;
        blockdev_t d10 = make_dev(&r10, 2u * 1024u * 1024u);
        tushifs_t fs10;
        tushifs_stat_t st10;
        uint64_t n10 = 0;
        char name10[32];
        int setup = tushifs_format(&d10) == 0 &&
                    tushifs_mount(&fs10, &d10) == 0 &&
                    tushifs_create(&fs10, "/d", 1) == 0;
        for (int i = 0; setup && i < 64; i++) {
            snprintf(name10, sizeof(name10), "/d/f%02d", i);
            setup = tushifs_create(&fs10, name10, 0) == 0;
        }
        setup = setup && tushifs_create(&fs10, "/src", 0) == 0 &&
                tushifs_write(&fs10, "/src", 0, "data", 4,
                              &n10) == 0 &&
                tushifs_create(&fs10, "/fill", 0) == 0;
        static uint8_t fillbuf[65536];
        memset(fillbuf, 0x5a, sizeof(fillbuf));
        uint64_t off = 0;
        while (setup && tushifs_free_blocks(&fs10) > 0) {
            int rc = tushifs_write(&fs10, "/fill", off, fillbuf,
                                   sizeof(fillbuf), &n10);
            off += n10;
            if (rc != 0)
                break;
            if (n10 == 0)
                break;
        }
        CHECK("rename nospc setup full", setup &&
                  tushifs_free_blocks(&fs10) == 0);
        CHECK("rename nospc new name refused",
              tushifs_rename(&fs10, "/src", "/d/newname") ==
                  TUSHIFS_ERR_NOSPC);
        CHECK("rename nospc src intact",
              tushifs_stat(&fs10, "/src", &st10) == 0);
        CHECK("rename nospc no partial dst",
              tushifs_stat(&fs10, "/d/newname", &st10) ==
                  TUSHIFS_ERR_NOENT);
        CHECK("rename replace on full fs in place",
              tushifs_rename(&fs10, "/src", "/d/f00") == 0);
        char buf10[8] = {0};
        CHECK("rename replace full content",
              tushifs_read(&fs10, "/d/f00", 0, buf10, 4, &n10) ==
                      0 &&
                  n10 == 4 && memcmp(buf10, "data", 4) == 0);
        free(r10.data);
    }


    {
        /* M14 symlinks: type 3 inode, target as content, never
         * followed by this layer, persisted across remount. */
        ramdisk_t r11;
        blockdev_t d11 = make_dev(&r11, 4u * 1024u * 1024u);
        tushifs_t fs11, fs11b;
        tushifs_stat_t st11;
        uint64_t n11 = 0;
        char buf11[160] = {0};
        int setup = tushifs_format(&d11) == 0 &&
                    tushifs_mount(&fs11, &d11) == 0 &&
                    tushifs_create(&fs11, "/real", 0) == 0 &&
                    tushifs_write(&fs11, "/real", 0, "data", 4,
                                  &n11) == 0 &&
                    tushifs_create(&fs11, "/dir", 1) == 0;
        CHECK("symlink setup", setup);
        CHECK("symlink create",
              tushifs_symlink(&fs11, "/link", "/real", 1000,
                              1000) == 0);
        CHECK("symlink stat type/perms/size/owner",
              tushifs_stat(&fs11, "/link", &st11) == 0 &&
              st11.type == TUSHIFS_TYPE_LINK && !st11.is_dir &&
              st11.perms == 0777 && st11.size == 5 &&
              st11.owner_uid == 1000);
        CHECK("symlink readlink",
              tushifs_readlink(&fs11, "/link", buf11,
                               sizeof(buf11), &n11) == 0 &&
              n11 == 5 && strcmp(buf11, "/real") == 0);
        CHECK("symlink readlink truncated cap",
              tushifs_readlink(&fs11, "/link", buf11, 3,
                               &n11) == 0 && n11 == 5 &&
              memcmp(buf11, "/re", 3) == 0);
        CHECK("readlink non-link INVAL",
              tushifs_readlink(&fs11, "/real", buf11,
                               sizeof(buf11), &n11) ==
                  TUSHIFS_ERR_INVAL);
        CHECK("symlink existing name EXIST",
              tushifs_symlink(&fs11, "/link", "/dir", 0, 0) ==
                  TUSHIFS_ERR_EXIST);
        CHECK("symlink dangling allowed",
              tushifs_symlink(&fs11, "/dangling", "/nope", 0,
                              0) == 0 &&
              tushifs_stat(&fs11, "/dangling", &st11) == 0 &&
              st11.type == TUSHIFS_TYPE_LINK);
        CHECK("symlink empty target INVAL",
              tushifs_symlink(&fs11, "/bad1", "", 0, 0) ==
                  TUSHIFS_ERR_INVAL);
        {
            char longt[200];
            memset(longt, 'a', sizeof(longt) - 1);
            longt[sizeof(longt) - 1] = 0;
            CHECK("symlink overlong target INVAL",
                  tushifs_symlink(&fs11, "/bad2", longt, 0,
                                  0) == TUSHIFS_ERR_INVAL);
        }
        CHECK("symlink intermediate NOTDIR (no follow here)",
              tushifs_stat(&fs11, "/link/x", &st11) ==
                  TUSHIFS_ERR_NOTDIR);
        CHECK("symlink rename moves link",
              tushifs_rename(&fs11, "/link", "/link2") == 0 &&
              tushifs_readlink(&fs11, "/link2", buf11,
                               sizeof(buf11), &n11) == 0 &&
              strcmp(buf11, "/real") == 0);
        CHECK("rename file over symlink replaces link",
              tushifs_create(&fs11, "/srcf", 0) == 0 &&
              tushifs_rename(&fs11, "/srcf", "/link2") == 0 &&
              tushifs_stat(&fs11, "/link2", &st11) == 0 &&
              st11.type == TUSHIFS_TYPE_FILE);
        CHECK("rename dir over symlink NOTDIR",
              tushifs_symlink(&fs11, "/link3", "/real", 0,
                              0) == 0 &&
              tushifs_rename(&fs11, "/dir", "/link3") ==
                  TUSHIFS_ERR_NOTDIR);
        CHECK("chmod sticky bit stored (12 bits)",
              tushifs_chmod(&fs11, "/dir", 01777) == 0 &&
              tushifs_stat(&fs11, "/dir", &st11) == 0 &&
              st11.perms == 01777);
        CHECK("symlink remount persists",
              tushifs_mount(&fs11b, &d11) == 0 &&
              tushifs_readlink(&fs11b, "/link3", buf11,
                               sizeof(buf11), &n11) == 0 &&
              strcmp(buf11, "/real") == 0 &&
              tushifs_stat(&fs11b, "/dir", &st11) == 0 &&
              st11.perms == 01777);
        CHECK("symlink unlink keeps target",
              tushifs_unlink(&fs11b, "/link3") == 0 &&
              tushifs_stat(&fs11b, "/real", &st11) == 0 &&
              st11.type == TUSHIFS_TYPE_FILE);
        free(r11.data);
    }

    {
        /* Timestamps: real a/m/c in the old reserved inode tail.
         * No clock = old image behaviour (epoch, no stamps);
         * with a clock every mutation stamps like Linux. */
        ramdisk_t r12;
        blockdev_t d12 = make_dev(&r12, 4u * 1024u * 1024u);
        tushifs_t fs12, fs12b;
        tushifs_stat_t st12;
        uint64_t n12 = 0;
        char buf12[16] = {0};
        int setup = tushifs_format(&d12) == 0 &&
                    tushifs_mount(&fs12, &d12) == 0 &&
                    tushifs_create(&fs12, "/old", 0) == 0 &&
                    tushifs_write(&fs12, "/old", 0, "x", 1,
                                  &n12) == 0;
        CHECK("ts setup no-clock", setup);
        CHECK("ts old image epoch without clock",
              tushifs_stat(&fs12, "/old", &st12) == 0 &&
              time_eq(st12.atime, 0, 0) &&
              time_eq(st12.mtime, 0, 0) &&
              time_eq(st12.ctime, 0, 0));
        fake_now.sec = 1700000000;
        fake_now.nsec = 123456789;
        tushifs_set_clock(&fs12, fake_clock, NULL);
        CHECK("ts create stamps a/m/c and parent",
              tushifs_create(&fs12, "/dir", 1) == 0 &&
              tushifs_stat(&fs12, "/dir", &st12) == 0 &&
              time_eq(st12.atime, 1700000000, 123456789) &&
              time_eq(st12.mtime, 1700000000, 123456789) &&
              time_eq(st12.ctime, 1700000000, 123456789) &&
              tushifs_stat(&fs12, "/", &st12) == 0 &&
              time_eq(st12.mtime, 1700000000, 123456789));
        fake_now.sec = 1700000100;
        fake_now.nsec = 0;
        CHECK("ts write stamps m/c not a, parent m/c",
              tushifs_create(&fs12, "/dir/f", 0) == 0 &&
              tushifs_write(&fs12, "/dir/f", 0, "data", 4,
                            &n12) == 0 &&
              tushifs_stat(&fs12, "/dir/f", &st12) == 0 &&
              time_eq(st12.mtime, 1700000100, 0) &&
              time_eq(st12.ctime, 1700000100, 0) &&
              time_eq(st12.atime, 1700000100, 0) &&
              tushifs_stat(&fs12, "/dir", &st12) == 0 &&
              time_eq(st12.mtime, 1700000100, 0));
        /* Explicit set: atime kept (NULL), mtime exact, ctime now. */
        fake_now.sec = 1700000200;
        {
            tushifs_time_t mt = {1000000000, 42};
            CHECK("ts set_times explicit + omit + ctime now",
                  tushifs_set_times(&fs12, "/dir/f", NULL, &mt) == 0 &&
                  tushifs_stat(&fs12, "/dir/f", &st12) == 0 &&
                  time_eq(st12.mtime, 1000000000, 42) &&
                  time_eq(st12.atime, 1700000100, 0) &&
                  time_eq(st12.ctime, 1700000200, 0));
            tushifs_time_t bad = {1000000000, 1000000000u};
            CHECK("ts set_times bad nsec INVAL unchanged",
                  tushifs_set_times(&fs12, "/dir/f", &bad, NULL) ==
                      TUSHIFS_ERR_INVAL &&
                  tushifs_stat(&fs12, "/dir/f", &st12) == 0 &&
                  time_eq(st12.atime, 1700000100, 0));
            tushifs_time_t at = {900000000, 7};
            CHECK("ts set_times atime only",
                  tushifs_set_times(&fs12, "/dir/f", &at, NULL) == 0 &&
                  tushifs_stat(&fs12, "/dir/f", &st12) == 0 &&
                  time_eq(st12.atime, 900000000, 7) &&
                  time_eq(st12.mtime, 1000000000, 42));
        }
        /* relatime: atime (2001) > mtime (2001-09... atime
         * 900000000 < mtime 1000000000) so a read bumps atime
         * to now; a second read an hour later does not. */
        fake_now.sec = 1700000300;
        CHECK("ts relatime read bumps stale atime",
              tushifs_read(&fs12, "/dir/f", 0, buf12, 4, &n12) == 0 &&
              tushifs_stat(&fs12, "/dir/f", &st12) == 0 &&
              time_eq(st12.atime, 1700000300, 0) &&
              time_eq(st12.mtime, 1000000000, 42));
        fake_now.sec = 1700003900;
        CHECK("ts relatime fresh atime not rewritten",
              tushifs_read(&fs12, "/dir/f", 0, buf12, 4, &n12) == 0 &&
              tushifs_stat(&fs12, "/dir/f", &st12) == 0 &&
              time_eq(st12.atime, 1700000300, 0));
        fake_now.sec = 1700000300 + 90000; /* >24 h later */
        CHECK("ts relatime 24h atime bumps again",
              tushifs_read(&fs12, "/dir/f", 0, buf12, 4, &n12) == 0 &&
              tushifs_stat(&fs12, "/dir/f", &st12) == 0 &&
              time_eq(st12.atime, 1700090300, 0));
        /* Equality edge (PR #19 round 3): Linux relatime bumps
         * while atime <= ctime, equality included. An explicit
         * set stamps ctime=now; a read in the same tick bumps
         * atime to that same now, so atime == ctime and the
         * next read bumps again. Only a strictly greater
         * atime is fresh. Pinned here with the fake clock so
         * the guest app never has to depend on tick phase:
         * musl-timestamps sleeps before its first relatime
         * read to establish atime > ctime deterministically. */
        fake_now.sec = 1700200000;
        fake_now.nsec = 0;
        {
            tushifs_time_t at = {900000000, 7};
            CHECK("ts relatime same-tick bump atime==ctime",
                  tushifs_set_times(&fs12, "/dir/f", &at, NULL) == 0 &&
                  tushifs_read(&fs12, "/dir/f", 0, buf12, 4,
                               &n12) == 0 &&
                  tushifs_stat(&fs12, "/dir/f", &st12) == 0 &&
                  time_eq(st12.atime, 1700200000, 0) &&
                  time_eq(st12.ctime, 1700200000, 0));
        }
        fake_now.sec = 1700203600; /* +1 h, atime == ctime */
        CHECK("ts relatime atime==ctime bumps again",
              tushifs_read(&fs12, "/dir/f", 0, buf12, 4, &n12) == 0 &&
              tushifs_stat(&fs12, "/dir/f", &st12) == 0 &&
              time_eq(st12.atime, 1700203600, 0));
        fake_now.sec = 1700207200; /* +1 h more, atime > ctime */
        CHECK("ts relatime atime>ctime fresh not rewritten",
              tushifs_read(&fs12, "/dir/f", 0, buf12, 4, &n12) == 0 &&
              tushifs_stat(&fs12, "/dir/f", &st12) == 0 &&
              time_eq(st12.atime, 1700203600, 0));
        /* chmod/chown: ctime only. */
        fake_now.sec = 1700100000;
        CHECK("ts chmod stamps ctime only",
              tushifs_chmod(&fs12, "/dir/f", 0600) == 0 &&
              tushifs_stat(&fs12, "/dir/f", &st12) == 0 &&
              time_eq(st12.ctime, 1700100000, 0) &&
              time_eq(st12.mtime, 1000000000, 42));
        fake_now.sec = 1700100100;
        CHECK("ts chown stamps ctime only",
              tushifs_chown(&fs12, "/dir/f", 1000, 1000) == 0 &&
              tushifs_stat(&fs12, "/dir/f", &st12) == 0 &&
              time_eq(st12.ctime, 1700100100, 0) &&
              st12.owner_uid == 1000);
        /* Zero-length write: no stamp. Truncate same size: stamp. */
        fake_now.sec = 1700100200;
        CHECK("ts zero write no stamp",
              tushifs_write(&fs12, "/dir/f", 0, "x", 0, &n12) == 0 &&
              tushifs_stat(&fs12, "/dir/f", &st12) == 0 &&
              time_eq(st12.mtime, 1000000000, 42));
        CHECK("ts truncate same size stamps m/c",
              tushifs_truncate(&fs12, "/dir/f", 4) == 0 &&
              tushifs_stat(&fs12, "/dir/f", &st12) == 0 &&
              time_eq(st12.mtime, 1700100200, 0) &&
              time_eq(st12.ctime, 1700100200, 0));
        /* Rename: ctime of moved, m/c of both parents, mtime kept. */
        fake_now.sec = 1700100300;
        CHECK("ts rename setup second dir",
              tushifs_create(&fs12, "/dir2", 1) == 0);
        fake_now.sec = 1700100400;
        CHECK("ts rename stamps ctime + parents",
              tushifs_rename(&fs12, "/dir/f", "/dir2/g") == 0 &&
              tushifs_stat(&fs12, "/dir2/g", &st12) == 0 &&
              time_eq(st12.ctime, 1700100400, 0) &&
              time_eq(st12.mtime, 1700100200, 0) &&
              tushifs_stat(&fs12, "/dir", &st12) == 0 &&
              time_eq(st12.mtime, 1700100400, 0) &&
              tushifs_stat(&fs12, "/dir2", &st12) == 0 &&
              time_eq(st12.mtime, 1700100400, 0));
        fake_now.sec = 1700100500;
        CHECK("ts unlink stamps parent",
              tushifs_unlink(&fs12, "/dir2/g") == 0 &&
              tushifs_stat(&fs12, "/dir2", &st12) == 0 &&
              time_eq(st12.mtime, 1700100500, 0) &&
              time_eq(st12.ctime, 1700100500, 0));
        /* Symlink times are its own. */
        fake_now.sec = 1700100600;
        {
            tushifs_time_t lt = {800000000, 5};
            CHECK("ts symlink own times",
                  tushifs_symlink(&fs12, "/link", "/old", 0, 0) == 0 &&
                  tushifs_set_times(&fs12, "/link", NULL, &lt) == 0 &&
                  tushifs_stat(&fs12, "/link", &st12) == 0 &&
                  time_eq(st12.mtime, 800000000, 5) &&
                  tushifs_stat(&fs12, "/old", &st12) == 0 &&
                  time_eq(st12.mtime, 0, 0));
        }
        /* Persistence across remount (clock reset by mount). */
        CHECK("ts remount persists times",
              tushifs_mount(&fs12b, &d12) == 0 &&
              tushifs_stat(&fs12b, "/link", &st12) == 0 &&
              time_eq(st12.mtime, 800000000, 5) &&
              time_eq(st12.ctime, 1700100600, 0) &&
              tushifs_stat(&fs12b, "/dir", &st12) == 0 &&
              time_eq(st12.mtime, 1700100400, 0));
        /* Corrupt nsec with a VALID checksum: mount refused.
         * Inode table for 4 MiB: bitmap 1 block, inodes start
         * at block 2; /old is inode 2 (first created), its
         * atime_nsec is at block2 + 2*128 + 84. */
        {
            uint8_t *inode = r12.data + 2u * 4096u + 2u * 128u;
            uint32_t bad_nsec = 1000000000u;
            uint32_t cksum;
            memcpy(inode + 84, &bad_nsec, 4);
            memset(inode + 68, 0, 4); /* checksum field zeroed */
            cksum = tushifs_crc32(inode, 128);
            memcpy(inode + 68, &cksum, 4);
            CHECK("ts corrupt nsec valid cksum mount refused",
                  tushifs_mount(&fs12b, &d12) ==
                      TUSHIFS_ERR_CORRUPT);
        }
        free(r12.data);
    }

    printf("SUMMARY pass=%d fail=%d\n", passed, failed);
    return failed ? 1 : 0;
}
