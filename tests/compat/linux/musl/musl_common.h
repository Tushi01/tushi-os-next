/* Shared check helper for the M13 musl named apps. A failed
 * check prints MUSL-FAIL <app> <n> and exits 99; success prints
 * the app marker and returns its documented exit code. */
#ifndef MUSL_COMMON_H
#define MUSL_COMMON_H
#include <stdio.h>
#include <stdlib.h>
static const char *musl_app_name;
#define CHECK(cond, n) do { \
    if (!(cond)) { \
        printf("MUSL-FAIL %s %d\n", musl_app_name, (n)); \
        fflush(stdout); \
        return 99; \
    } \
} while (0)
#endif
