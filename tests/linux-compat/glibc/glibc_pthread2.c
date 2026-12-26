/* glibc-pthread2: advanced pthreads under real glibc.
 * Exit 56. Beyond glibc-pthread (mutex/condvar/TLS/join):
 * barrier with serial-thread accounting, rwlock (concurrent
 * readers proven by a barrier inside the read lock, writer
 * exclusion), spinlock counter, pthread_once, thread-specific
 * data with destructor, unnamed semaphore producer/consumer,
 * recursive mutex, trylock EBUSY, cond timedwait ETIMEDOUT,
 * explicit stack size attribute, deferred cancellation with
 * cleanup handler. All totals exact. */
#define _GNU_SOURCE
#include "glibc_common.h"
#include <pthread.h>
#include <semaphore.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>

#define NT 4
#define ROUNDS 50

static pthread_barrier_t barrier;
static long barrier_serial_count;
static pthread_mutex_t count_lock = PTHREAD_MUTEX_INITIALIZER;

static void *barrier_worker(void *arg)
{
    (void)arg;
    for (int r = 0; r < ROUNDS; r++) {
        int rc = pthread_barrier_wait(&barrier);
        if (rc == PTHREAD_BARRIER_SERIAL_THREAD) {
            pthread_mutex_lock(&count_lock);
            barrier_serial_count++;
            pthread_mutex_unlock(&count_lock);
        } else if (rc != 0) {
            return (void *)1;
        }
    }
    return NULL;
}

static pthread_rwlock_t rwlock = PTHREAD_RWLOCK_INITIALIZER;
static pthread_barrier_t readers_in;
static long rw_value;
static int writer_saw_torn;

static void *reader_worker(void *arg)
{
    (void)arg;
    for (int r = 0; r < 20; r++) {
        if (pthread_rwlock_rdlock(&rwlock) != 0)
            return (void *)1;
        /* All readers inside the read lock at once: proves
         * shared (not exclusive) read locking. */
        if (r == 0)
            pthread_barrier_wait(&readers_in);
        long v = rw_value;
        if (v % 2 != 0)
            writer_saw_torn = 1;
        pthread_rwlock_unlock(&rwlock);
    }
    return NULL;
}

static void *writer_worker(void *arg)
{
    (void)arg;
    for (int r = 0; r < 20; r++) {
        if (pthread_rwlock_wrlock(&rwlock) != 0)
            return (void *)1;
        rw_value += 2; /* always even when visible */
        pthread_rwlock_unlock(&rwlock);
    }
    return NULL;
}

static pthread_spinlock_t spin;
static long spin_counter;

static void *spin_worker(void *arg)
{
    (void)arg;
    for (int i = 0; i < 10000; i++) {
        pthread_spin_lock(&spin);
        spin_counter++;
        pthread_spin_unlock(&spin);
    }
    return NULL;
}

static pthread_once_t once_ctl = PTHREAD_ONCE_INIT;
static long once_count;

static void once_init(void)
{
    once_count++;
}

static void *once_worker(void *arg)
{
    (void)arg;
    pthread_once(&once_ctl, once_init);
    return NULL;
}

static pthread_key_t key;
static long key_dtor_count;

static void key_dtor(void *p)
{
    if (p)
        key_dtor_count++;
}

static void *key_worker(void *arg)
{
    long id = (long)arg;
    pthread_setspecific(key, (void *)(id + 1));
    if ((long)pthread_getspecific(key) != id + 1)
        return (void *)1;
    return NULL; /* destructor runs at thread exit */
}

static sem_t sem;
static long sem_consumed;

static void *sem_producer(void *arg)
{
    (void)arg;
    for (int i = 0; i < 100; i++)
        sem_post(&sem);
    return NULL;
}

static void *sem_consumer(void *arg)
{
    (void)arg;
    for (int i = 0; i < 100; i++) {
        if (sem_wait(&sem) != 0)
            return (void *)1;
        pthread_mutex_lock(&count_lock);
        sem_consumed++;
        pthread_mutex_unlock(&count_lock);
    }
    return NULL;
}

static volatile int cleanup_ran;

static void cleanup_fn(void *arg)
{
    (void)arg;
    cleanup_ran = 1;
}

static void *cancel_worker(void *arg)
{
    (void)arg;
    pthread_cleanup_push(cleanup_fn, NULL);
    for (;;)
        pthread_testcancel();
    pthread_cleanup_pop(0);
    return NULL;
}

static int join_all(pthread_t *th, int n)
{
    for (int i = 0; i < n; i++) {
        void *rc = NULL;
        if (pthread_join(th[i], &rc) != 0 || rc != NULL)
            return -1;
    }
    return 0;
}

int main(void)
{
    glibc_app_name = "glibc-pthread2";
    pthread_t th[NT];

    /* Barrier: exactly one serial thread per round. */
    CHECK(pthread_barrier_init(&barrier, NULL, NT) == 0, 1);
    for (int i = 0; i < NT; i++)
        CHECK(pthread_create(&th[i], NULL, barrier_worker,
                             NULL) == 0, 2);
    CHECK(join_all(th, NT) == 0, 3);
    CHECK(barrier_serial_count == ROUNDS, 4);
    CHECK(pthread_barrier_destroy(&barrier) == 0, 5);

    /* Rwlock: NT concurrent readers + 1 writer. */
    CHECK(pthread_barrier_init(&readers_in, NULL, NT) == 0, 6);
    pthread_t wth;
    CHECK(pthread_create(&wth, NULL, writer_worker, NULL) == 0, 7);
    for (int i = 0; i < NT; i++)
        CHECK(pthread_create(&th[i], NULL, reader_worker,
                             NULL) == 0, 8);
    CHECK(join_all(th, NT) == 0, 9);
    void *wrc = NULL;
    CHECK(pthread_join(wth, &wrc) == 0 && wrc == NULL, 10);
    CHECK(rw_value == 40 && !writer_saw_torn, 11);
    CHECK(pthread_barrier_destroy(&readers_in) == 0, 12);

    /* Spinlock exact counter. */
    CHECK(pthread_spin_init(&spin, PTHREAD_PROCESS_PRIVATE) == 0,
          13);
    for (int i = 0; i < NT; i++)
        CHECK(pthread_create(&th[i], NULL, spin_worker, NULL) == 0,
              14);
    CHECK(join_all(th, NT) == 0, 15);
    CHECK(spin_counter == NT * 10000L, 16);
    CHECK(pthread_spin_destroy(&spin) == 0, 17);

    /* Once: initializer runs exactly once across NT threads. */
    for (int i = 0; i < NT; i++)
        CHECK(pthread_create(&th[i], NULL, once_worker, NULL) == 0,
              18);
    CHECK(join_all(th, NT) == 0, 19);
    CHECK(once_count == 1, 20);

    /* TSD with destructor per thread. */
    CHECK(pthread_key_create(&key, key_dtor) == 0, 21);
    for (long i = 0; i < NT; i++)
        CHECK(pthread_create(&th[i], NULL, key_worker,
                             (void *)i) == 0, 22);
    CHECK(join_all(th, NT) == 0, 23);
    CHECK(key_dtor_count == NT, 24);
    CHECK(pthread_key_delete(key) == 0, 25);

    /* Unnamed semaphore producer/consumer. */
    CHECK(sem_init(&sem, 0, 0) == 0, 26);
    pthread_t prod;
    CHECK(pthread_create(&prod, NULL, sem_producer, NULL) == 0, 27);
    CHECK(sem_consumer(NULL) == NULL, 28);
    void *prc = NULL;
    CHECK(pthread_join(prod, &prc) == 0 && prc == NULL, 29);
    CHECK(sem_consumed == 100, 30);
    int sval = -1;
    CHECK(sem_getvalue(&sem, &sval) == 0 && sval == 0, 31);
    CHECK(sem_destroy(&sem) == 0, 32);

    /* Recursive mutex + trylock EBUSY. */
    pthread_mutexattr_t mattr;
    CHECK(pthread_mutexattr_init(&mattr) == 0, 33);
    CHECK(pthread_mutexattr_settype(&mattr,
                                    PTHREAD_MUTEX_RECURSIVE) == 0,
          34);
    pthread_mutex_t rmutex;
    CHECK(pthread_mutex_init(&rmutex, &mattr) == 0, 35);
    CHECK(pthread_mutex_lock(&rmutex) == 0, 36);
    CHECK(pthread_mutex_lock(&rmutex) == 0, 37); /* recursive */
    CHECK(pthread_mutex_unlock(&rmutex) == 0, 38);
    CHECK(pthread_mutex_unlock(&rmutex) == 0, 39);
    CHECK(pthread_mutex_destroy(&rmutex) == 0, 40);
    CHECK(pthread_mutexattr_destroy(&mattr) == 0, 41);

    pthread_mutex_t plain = PTHREAD_MUTEX_INITIALIZER;
    CHECK(pthread_mutex_lock(&plain) == 0, 42);
    /* Same thread trylock on a normal mutex: EBUSY (glibc
     * detects the owner via futex word). */
    CHECK(pthread_mutex_trylock(&plain) == EBUSY, 43);
    CHECK(pthread_mutex_unlock(&plain) == 0, 44);
    CHECK(pthread_mutex_trylock(&plain) == 0, 45);
    CHECK(pthread_mutex_unlock(&plain) == 0, 46);

    /* Cond timedwait: real timeout, ETIMEDOUT. */
    pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
    pthread_mutex_t cmutex = PTHREAD_MUTEX_INITIALIZER;
    struct timespec ts;
    CHECK(clock_gettime(CLOCK_REALTIME, &ts) == 0, 47);
    ts.tv_nsec += 50 * 1000 * 1000; /* +50 ms */
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    CHECK(pthread_mutex_lock(&cmutex) == 0, 48);
    int trc = pthread_cond_timedwait(&cond, &cmutex, &ts);
    CHECK(trc == ETIMEDOUT, 49);
    CHECK(pthread_mutex_unlock(&cmutex) == 0, 50);

    /* Explicit stack size attribute is honoured. */
    pthread_attr_t attr;
    CHECK(pthread_attr_init(&attr) == 0, 51);
    CHECK(pthread_attr_setstacksize(&attr, 256 * 1024) == 0, 52);
    size_t stacksz = 0;
    CHECK(pthread_attr_getstacksize(&attr, &stacksz) == 0 &&
          stacksz == 256 * 1024, 53);
    CHECK(pthread_create(&th[0], &attr, once_worker, NULL) == 0, 54);
    void *arc = NULL;
    CHECK(pthread_join(th[0], &arc) == 0 && arc == NULL, 55);
    CHECK(pthread_attr_destroy(&attr) == 0, 56);

    /* Deferred cancellation runs the cleanup handler. */
    CHECK(pthread_create(&th[0], NULL, cancel_worker, NULL) == 0,
          57);
    /* Let it reach the testcancel loop. */
    for (int i = 0; i < 100 && !cleanup_ran; i++) {
        sched_yield();
        if (i == 50)
            pthread_cancel(th[0]);
    }
    void *crc = NULL;
    CHECK(pthread_join(th[0], &crc) == 0, 58);
    CHECK(crc == PTHREAD_CANCELED, 59);
    CHECK(cleanup_ran == 1, 60);

    printf("GLIBC-PTHREAD2-OK barrier=%ld spin=%ld once=%ld "
           "dtor=%ld sem=%ld\n",
           barrier_serial_count, spin_counter, once_count,
           key_dtor_count, sem_consumed);
    fflush(stdout);
    return 56;
}
