/* musl-pthread: static musl pthreads. Exit 36. */
#include "musl_common.h"
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <fcntl.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static long counter;
static __thread long tls_counter;
static int shared_fd = -1;

static void *worker(void *arg)
{
    long n = (long)arg;
    for (long i = 0; i < n; i++) {
        pthread_mutex_lock(&lock);
        counter++;
        pthread_mutex_unlock(&lock);
        tls_counter++;
    }
    return (void *)(tls_counter);
}

/* condvar producer/consumer */
static pthread_mutex_t qlock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t qcond = PTHREAD_COND_INITIALIZER;
static int qvalue, qready;
static void *producer(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&qlock);
    qvalue = 4242;
    qready = 1;
    pthread_cond_signal(&qcond);
    pthread_mutex_unlock(&qlock);
    return NULL;
}

static void *opener(void *arg)
{
    (void)arg;
    /* CLONE_FILES: fd opened in a thread is visible to main. */
    shared_fd = open("/etc/motd", O_RDONLY);
    return NULL;
}

int main(void)
{
    musl_app_name = "musl-pthread";
    pthread_t th[4];
    for (int i = 0; i < 4; i++) {
        int rc = pthread_create(&th[i], NULL, worker,
                                (void *)10000L);
        if (rc != 0)
            printf("pthread_create rc=%d\n", rc);
        CHECK(rc == 0, 1);
    }
    for (int i = 0; i < 4; i++) {
        void *ret = NULL;
        CHECK(pthread_join(th[i], &ret) == 0, 2);
        CHECK((long)ret == 10000, 3); /* __thread per-thread */
    }
    CHECK(counter == 40000, 4); /* exact mutex total */
    CHECK(tls_counter == 0, 5); /* main TLS untouched */
    pthread_t prod;
    CHECK(pthread_create(&prod, NULL, producer, NULL) == 0, 6);
    pthread_mutex_lock(&qlock);
    while (!qready)
        pthread_cond_wait(&qcond, &qlock);
    CHECK(qvalue == 4242, 7);
    pthread_mutex_unlock(&qlock);
    CHECK(pthread_join(prod, NULL) == 0, 8);
    pthread_t op;
    CHECK(pthread_create(&op, NULL, opener, NULL) == 0, 9);
    CHECK(pthread_join(op, NULL) == 0, 10);
    CHECK(shared_fd >= 3, 11);
    char buf[8] = {0};
    CHECK(read(shared_fd, buf, 1) == 1, 12);
    CHECK(close(shared_fd) == 0, 13);
    printf("MUSL-PTHREAD-OK\n");
    return 36;
}
