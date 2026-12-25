/* musl-dyn-lib: dynamic musl + DT_NEEDED libmusltest.so.
 * Exit 42. Library dtor prints MUSL-LIB-DTOR-OK at exit. */
#include "musl_common.h"

extern int musltest_data;
extern __thread long musltest_tls;
int musltest_add(int, int);
int musltest_ctor_ran(void);

__attribute__((constructor)) static void exe_ctor(void)
{
    printf("MUSL-EXE-CTOR-OK\n");
    fflush(stdout);
}

int main(void)
{
    musl_app_name = "musl-dyn-lib";
    CHECK(musltest_ctor_ran() == 1, 1);
    CHECK(musltest_add(1, 2) == 103, 2);
    musltest_data = 5;
    CHECK(musltest_add(1, 2) == 8, 3);
    CHECK(musltest_tls == 7, 4);
    musltest_tls = 123;
    CHECK(musltest_tls == 123, 5);
    printf("MUSL-DYN-LIB-OK\n");
    return 42;
}
