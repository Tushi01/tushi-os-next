/* glibc-hello: dynamic glibc via real ld-linux. Exit 51.
 * Exercises: ld-linux load of libc.so.6 (symbol versioning,
 * IRELATIVE/IFUNC, RELRO mprotect, TLS setup), printf/puts,
 * snprintf, getuid, getauxval, uname, malloc/free, exit_group
 * via return from main. */
#include "glibc_common.h"
#include <string.h>
#include <unistd.h>
#include <sys/auxv.h>
#include <sys/utsname.h>

int main(void)
{
    glibc_app_name = "glibc-hello";
    char buf[96];
    snprintf(buf, sizeof(buf), "GLIBC-HELLO printf %d %s", 99,
             "versioned-symbols");
    puts(buf);
    CHECK(getuid() == 1000, 1);
    CHECK(getauxval(AT_PAGESZ) == 4096, 2);
    struct utsname uts;
    CHECK(uname(&uts) == 0, 3);
    printf("GLIBC-UNAME %s %s %s\n", uts.sysname, uts.release,
           uts.machine);
    void *p = malloc(8192);
    CHECK(p != NULL, 4);
    memset(p, 0x5a, 8192);
    CHECK(((unsigned char *)p)[8191] == 0x5a, 5);
    free(p);
    /* IFUNC-selected string/memory routines (glibc multiarch). */
    char dst[64];
    memcpy(dst, "ifunc-memcpy-ok", 16);
    CHECK(strcmp(dst, "ifunc-memcpy-ok") == 0, 6);
    CHECK(strlen(dst) == 15, 7);
    printf("GLIBC-HELLO-OK\n");
    fflush(stdout);
    return 51;
}
