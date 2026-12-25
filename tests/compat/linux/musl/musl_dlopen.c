/* musl-dlopen: dynamic musl dlopen/dlsym/dlclose. Exit 43. */
#include "musl_common.h"
#include <dlfcn.h>
#include <string.h>

int main(void)
{
    musl_app_name = "musl-dlopen";
    void *h = dlopen("/lib/libmusltest.so", RTLD_NOW);
    CHECK(h != NULL, 1);
    int (*add)(int, int) = (int (*)(int, int))dlsym(h,
                                                    "musltest_add");
    CHECK(add != NULL, 2);
    CHECK(add(20, 22) == 142, 3);
    int *data = (int *)dlsym(h, "musltest_data");
    CHECK(data != NULL && *data == 100, 4);
    CHECK(dlclose(h) == 0, 5);
    void *bad = dlopen("/lib/no-such-lib.so", RTLD_NOW);
    CHECK(bad == NULL && dlerror() != NULL, 6);
    printf("MUSL-DLOPEN-OK\n");
    return 43;
}
