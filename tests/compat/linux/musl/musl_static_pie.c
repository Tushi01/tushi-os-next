/* musl-static-pie: musl static-PIE (PT_DYNAMIC, no PT_INTERP,
 * self-relocating). Exit 45. */
#include "musl_common.h"
#include <string.h>

int main(void)
{
    musl_app_name = "musl-static-pie";
    void *p = malloc(8192);
    CHECK(p != NULL, 1);
    memset(p, 0xa5, 8192);
    free(p);
    printf("MUSL-STATIC-PIE-OK\n");
    return 45;
}
