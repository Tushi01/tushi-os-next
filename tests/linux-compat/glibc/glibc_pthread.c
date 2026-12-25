/* glibc-pthread: pthreads under real glibc. Exit 53.
 * Exercises pthread_create (clone3 -> ENOSYS fallback to
 * clone, or clone directly), per-thread TLS (__thread in the
 * executable, DTV via ld-linux), mutex + condvar (futex),
 * join (clear_tid futex), sched_getaffinity via
 * pthread_getaffinity_np if available. */
#include "glibc_common.h"
#include <pthread.h>
#include <string.h>
#include <unistd.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static long counter;
static int ready;
static __thread int tls_val;

static void *worker(void *arg)
{
    long id = (long)arg;
    tls_val = (int)(1000 + id);
    pthread_mutex_lock(&lock);
    while (!ready)
        pthread_cond_wait(&cond, &lock);
    pthread_mutex_unlock(&lock);
    for (int i = 0; i < 10000; i++) {
        pthread_mutex_lock(&lock);
        counter++;
        pthread_mutex_unlock(&lock);
    }
    if (tls_val != (int)(1000 + id))
        return (void *)1;
    return NULL;
}

int main(void)
{
    glibc_app_name = "glibc-pthread";
    tls_val = 42;
    enum { NT = 4 };
    pthread_t th[NT];
    for (long i = 0; i < NT; i++)
        CHECK(pthread_create(&th[i], NULL, worker, (void *)i) == 0,
              1);
    pthread_mutex_lock(&lock);
    ready = 1;
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
    for (int i = 0; i < NT; i++) {
        void *rc = NULL;
        CHECK(pthread_join(th[i], &rc) == 0, 2);
        CHECK(rc == NULL, 3);
    }
    CHECK(counter == NT * 10000L, 4);
    CHECK(tls_val == 42, 5);
    printf("GLIBC-PTHREAD-OK counter=%ld\n", counter);
    fflush(stdout);
    return 53;
}
