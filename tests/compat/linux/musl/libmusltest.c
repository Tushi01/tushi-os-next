/* libmusltest.so: our shared library for the dynamic musl apps
 * (DT_NEEDED, PLT/GOT relocations, ctor/dtor, __thread in .so).
 * Built with musl-gcc -shared; installed as /lib/libmusltest.so. */
#include <stdio.h>

int musltest_data = 100;
static int ctor_ran;
__thread long musltest_tls = 7;

__attribute__((constructor)) static void musltest_ctor(void)
{
    ctor_ran = 1;
    printf("MUSL-LIB-CTOR-OK\n");
    fflush(stdout);
}

__attribute__((destructor)) static void musltest_dtor(void)
{
    printf("MUSL-LIB-DTOR-OK\n");
    fflush(stdout);
}

int musltest_add(int a, int b)
{
    return a + b + musltest_data;
}

int musltest_ctor_ran(void)
{
    return ctor_ran;
}
