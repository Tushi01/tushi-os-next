/* musl-dyn-tls: __thread in exe and in .so, main + thread.
 * Exit 44. */
#include "musl_common.h"
#include <pthread.h>

static __thread long exe_tls = 11;
extern __thread long musltest_tls;
int musltest_add(int, int);

static void *worker(void *arg)
{
    (void)arg;
    if (exe_tls != 11 || musltest_tls != 7)
        return (void *)1L;
    exe_tls = 22;
    musltest_tls = 33;
    if (exe_tls != 22 || musltest_tls != 33)
        return (void *)2L;
    return NULL;
}

int main(void)
{
    musl_app_name = "musl-dyn-tls";
    CHECK(exe_tls == 11 && musltest_tls == 7, 1);
    exe_tls = 55;
    musltest_tls = 66;
    pthread_t th;
    CHECK(pthread_create(&th, NULL, worker, NULL) == 0, 2);
    void *ret = NULL;
    CHECK(pthread_join(th, &ret) == 0 && ret == NULL, 3);
    CHECK(exe_tls == 55 && musltest_tls == 66, 4);
    CHECK(musltest_add(0, 0) == 100, 5);
    printf("MUSL-DYN-TLS-OK\n");
    return 44;
}
