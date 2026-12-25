/* musl-dyn-hello: dynamic musl via real ld-musl. Exit 41. */
#include "musl_common.h"
#include <string.h>
#include <unistd.h>

int main(void)
{
    musl_app_name = "musl-dyn-hello";
    char buf[64];
    snprintf(buf, sizeof(buf), "MUSL-DYN-HELLO printf %d", 99);
    puts(buf);
    CHECK(getuid() == 1000, 1);
    void *p = malloc(4096);
    CHECK(p != NULL, 2);
    memset(p, 0x5a, 4096);
    free(p);
    printf("MUSL-DYN-HELLO-OK\n");
    return 41;
}
