/* musl-hello: static musl, printf/stdio/env/auxv. Exit 31. */
#include "musl_common.h"
#include <string.h>
#include <unistd.h>
#include <sys/auxv.h>
#include <dlfcn.h>

int main(int argc, char **argv)
{
    musl_app_name = "musl-hello";
    CHECK(argc >= 1 && argv[0] && argv[0][0], 1);
    char buf[64];
    int n = snprintf(buf, sizeof(buf), "MUSL-HELLO printf %d %s %.1f",
                     42, "ok", 2.5);
    CHECK(n > 0 && strstr(buf, "42 ok 2.5"), 2);
    puts(buf);
    const char *path = getenv("PATH");
    CHECK(path && path[0] == '/', 3);
    CHECK(getauxval(AT_PAGESZ) == 4096, 4);
    CHECK(getauxval(AT_SECURE) == 0, 5);
    CHECK(getuid() == 1000 && geteuid() == 1000, 6);
    /* Static musl has no dynamic loading: dlopen must fail
     * honestly, declared in the application matrix. */
    CHECK(dlopen("libc.so", RTLD_NOW) == NULL, 7);
    printf("MUSL-HELLO-OK\n");
    return 31;
}
