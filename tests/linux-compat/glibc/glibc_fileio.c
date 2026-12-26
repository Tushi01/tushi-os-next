/* glibc-fileio: stdio file I/O + malloc stress under real
 * glibc. Exit 52. Exercises fopen/fprintf/fgets/fseek/ftell,
 * stat/access/unlink, malloc/calloc/realloc pattern checks
 * (brk + mmap arenas), qsort, snprintf/sscanf %f (strtod
 * IFUNC/locale fallback with no locale archive), getenv. */
#include "glibc_common.h"
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/syscall.h>

static int cmp_int(const void *a, const void *b)
{
    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

int main(void)
{
    glibc_app_name = "glibc-fileio";
    const char *path = "/home/glibc-fileio.txt";
    FILE *f = fopen(path, "w+");
    CHECK(f != NULL, 1);
    CHECK(fprintf(f, "glibc stdio %d\nsecond line\n", 1234) > 0, 2);
    CHECK(fflush(f) == 0, 3);
    CHECK(fseek(f, 0, SEEK_SET) == 0, 4);
    char line[128];
    CHECK(fgets(line, sizeof(line), f) != NULL, 5);
    CHECK(strcmp(line, "glibc stdio 1234\n") == 0, 6);
    CHECK(fgets(line, sizeof(line), f) != NULL, 7);
    CHECK(strcmp(line, "second line\n") == 0, 8);
    long pos = ftell(f);
    CHECK(pos == 29, 9);
    CHECK(fclose(f) == 0, 10);
    struct stat st;
    CHECK(stat(path, &st) == 0 && st.st_size == 29, 11);
    CHECK(access(path, R_OK | W_OK) == 0, 12);
    CHECK(unlink(path) == 0, 13);
    CHECK(access(path, F_OK) != 0, 14);

    /* malloc: small (brk arena) + large (mmap) pattern checks. */
    enum { N = 64 };
    unsigned char *ptrs[N];
    for (int i = 0; i < N; i++) {
        size_t sz = 64u << (i % 10); /* 64 B .. 32 KiB */
        ptrs[i] = malloc(sz);
        CHECK(ptrs[i] != NULL, 20);
        memset(ptrs[i], 0xa0 + i, sz);
    }
    for (int i = 0; i < N; i++) {
        size_t sz = 64u << (i % 10);
        CHECK(ptrs[i][0] == (unsigned char)(0xa0 + i), 21);
        CHECK(ptrs[i][sz - 1] == (unsigned char)(0xa0 + i), 22);
        free(ptrs[i]);
    }
    unsigned char *big = calloc(1, 1024 * 1024);
    CHECK(big != NULL, 23);
    CHECK(big[0] == 0 && big[1024 * 1024 - 1] == 0, 24);
    memset(big, 0x3c, 1024 * 1024);
    big = realloc(big, 2 * 1024 * 1024);
    CHECK(big != NULL, 25);
    CHECK(big[1024 * 1024 - 1] == 0x3c, 26);
    free(big);

    int vals[100];
    for (int i = 0; i < 100; i++)
        vals[i] = 100 - i;
    qsort(vals, 100, sizeof(int), cmp_int);
    for (int i = 0; i < 100; i++)
        CHECK(vals[i] == i + 1, 27);

    char fbuf[64];
    snprintf(fbuf, sizeof(fbuf), "%.3f", 3.14159);
    CHECK(strcmp(fbuf, "3.142") == 0, 28);
    double d = 0;
    CHECK(sscanf("2.5", "%lf", &d) == 1 && d > 2.49 && d < 2.51, 29);
    const char *home = getenv("HOME");
    CHECK(home != NULL && home[0] == '/', 30);

    /* mincore (27, grep-sys probe): mapped+present pages report
     * bit0, unmapped range is ENOMEM, unaligned addr EINVAL. */
    unsigned char *mm = mmap(NULL, 8192, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(mm != MAP_FAILED, 31);
    mm[0] = 1;
    mm[4096] = 2;
    unsigned char vec[2] = {0, 0};
    CHECK(mincore(mm, 8192, vec) == 0, 32);
    CHECK((vec[0] & 1) && (vec[1] & 1), 33);
    CHECK(mincore(mm + 1, 4096, vec) != 0 && errno == EINVAL, 34);
    CHECK(munmap(mm, 8192) == 0, 35);
    CHECK(mincore(mm, 8192, vec) != 0 && errno == ENOMEM, 36);

    /* copy_file_range (326): explicit offsets, fd offsets
     * untouched, contents exact; flags != 0 is EINVAL. */
    int in = open("/etc/motd", O_RDONLY);
    CHECK(in >= 0, 37);
    const char *dst = "/home/glibc-copy.txt";
    int out = open(dst, O_RDWR | O_CREAT | O_TRUNC, 0644);
    CHECK(out >= 0, 38);
    loff_t oi = 0, oo = 0;
    ssize_t copied = syscall(SYS_copy_file_range, in, &oi, out,
                             &oo, (size_t)4096, 0u);
    CHECK(copied == 27, 39); /* "Benvenuto su Tushi OS NEXT\n" */
    CHECK(oi == 27 && oo == 27, 40);
    CHECK(lseek(in, 0, SEEK_CUR) == 0, 41);
    char cbuf[64] = {0};
    CHECK(pread(out, cbuf, sizeof(cbuf) - 1, 0) == 27, 42);
    CHECK(strcmp(cbuf, "Benvenuto su Tushi OS NEXT\n") == 0, 43);
    oi = oo = 0;
    CHECK(syscall(SYS_copy_file_range, in, &oi, out, &oo,
                  (size_t)1, 1u) < 0 && errno == EINVAL, 44);
    /* regular files only: /dev/zero and /proc are EINVAL */
    int zfd = open("/dev/zero", O_RDONLY);
    CHECK(zfd >= 0, 45);
    oi = oo = 0;
    CHECK(syscall(SYS_copy_file_range, zfd, &oi, out, &oo,
                  (size_t)16, 0u) < 0 && errno == EINVAL,
          45);
    close(zfd);
    int pfd = open("/proc/version", O_RDONLY);
    CHECK(pfd >= 0, 45);
    oi = oo = 0;
    CHECK(syscall(SYS_copy_file_range, pfd, &oi, out, &oo,
                  (size_t)16, 0u) < 0 && errno == EINVAL,
          45);
    close(pfd);
    CHECK(close(in) == 0 && close(out) == 0, 45);
    CHECK(unlink(dst) == 0, 46);

    printf("GLIBC-FILEIO-OK\n");
    fflush(stdout);
    return 52;
}
