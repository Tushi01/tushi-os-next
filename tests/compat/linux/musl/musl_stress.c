/* musl-stress: static musl malloc/stdio/string stress. Exit 33. */
#include "musl_common.h"
#include <string.h>
#include <stdint.h>

static int cmp_int(const void *a, const void *b)
{
    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

int main(void)
{
    musl_app_name = "musl-stress";
    /* Many allocations, pattern-verified, realloc growth. */
    enum { N = 128 };
    unsigned char *p[N];
    for (int i = 0; i < N; i++) {
        size_t sz = 16 + (size_t)i * 37;
        p[i] = malloc(sz);
        CHECK(p[i] != NULL, 1);
        memset(p[i], i, sz);
    }
    for (int i = 0; i < N; i++) {
        size_t sz = 16 + (size_t)i * 37;
        for (size_t j = 0; j < sz; j++)
            CHECK(p[i][j] == (unsigned char)i, 2);
    }
    unsigned char *big = malloc(1024 * 1024);
    CHECK(big != NULL, 3);
    for (size_t i = 0; i < 1024 * 1024; i += 4096)
        big[i] = (unsigned char)(i >> 12);
    big = realloc(big, 2 * 1024 * 1024);
    CHECK(big != NULL, 4);
    CHECK(big[0] == 0 && big[512 * 1024] == 128, 5);
    free(big);
    int *zero = calloc(256, sizeof(int));
    CHECK(zero && zero[0] == 0 && zero[255] == 0, 6);
    free(zero);
    for (int i = 0; i < N; i += 2)
        free(p[i]);
    for (int i = 1; i < N; i += 2)
        free(p[i]);
    /* qsort + bsearch */
    int arr[1000];
    unsigned seed = 12345;
    for (int i = 0; i < 1000; i++) {
        seed = seed * 1103515245 + 12345;
        arr[i] = (int)(seed >> 16) & 0x7fff;
    }
    qsort(arr, 1000, sizeof(int), cmp_int);
    for (int i = 1; i < 1000; i++)
        CHECK(arr[i - 1] <= arr[i], 7);
    /* stdio formatting round-trip */
    char buf[128];
    int n = snprintf(buf, sizeof(buf), "%d|%04x|%.3f|%s|%c",
                     -7, 0xabcu, 3.14159, "musl", 'Z');
    CHECK(n > 0 && strcmp(buf, "-7|0abc|3.142|musl|Z") == 0, 8);
    int a; unsigned b; double c; char s[16]; char ch;
    CHECK(sscanf(buf, "%d|%x|%lf|%15[^|]|%c",
                 &a, &b, &c, s, &ch) == 5, 9);
    CHECK(a == -7 && b == 0xabc && ch == 'Z' &&
          strcmp(s, "musl") == 0, 10);
    printf("MUSL-STRESS-OK\n");
    return 33;
}
