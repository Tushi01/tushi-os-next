/* Shared check helper for the glibc named apps (SWARM track C).
 * A failed check prints GLIBC-FAIL <app> <n> and exits 99;
 * success prints the app marker and returns its documented
 * exit code. These sources are compiled UNMODIFIED with the
 * host gcc against the host glibc (Ubuntu 24.04, glibc 2.39):
 * PT_INTERP /lib64/ld-linux-x86-64.so.2, DT_NEEDED libc.so.6,
 * symbol versions GLIBC_2.x resolved by the real ld-linux. */
#ifndef GLIBC_COMMON_H
#define GLIBC_COMMON_H
#include <stdio.h>
#include <stdlib.h>
static const char *glibc_app_name;
#define CHECK(cond, n) do { \
    if (!(cond)) { \
        printf("GLIBC-FAIL %s %d\n", glibc_app_name, (n)); \
        fflush(stdout); \
        return 99; \
    } \
} while (0)
#endif
