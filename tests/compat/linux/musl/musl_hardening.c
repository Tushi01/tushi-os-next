/* Track E hardening named app (static-PIE musl, exit 56):
 * getrandom + /dev/random|urandom + AT_RANDOM produce
 * distinct non-degenerate bytes; stack/mmap/PIE placement is
 * inside the declared ASLR windows and differs across an
 * exec of the same binary (fork+exec self, addresses via
 * pipe); hostile syscall pointers (kernel VA, unmapped, RO
 * text) still return EFAULT -- with SMAP live a validation
 * miss here would fault ring 0 instead. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include "musl_common.h"

extern char **environ;

#define STACK_TOP_MAX 0x00007FFFFFFFE000ULL
#define MMAP_ARENA_MIN 0x0000700000000000ULL
#define MMAP_ARENA_MAX 0x00007F0000000000ULL
#define PIE_MIN 0x10000000ULL
#define PIE_MAX 0x30000000ULL

struct addrs {
    uint64_t stack;
    uint64_t mmap;
    uint64_t main_fn;
    uint8_t at_random[16];
};

static int collect(struct addrs *a)
{
    volatile char marker = 0;
    a->stack = (uint64_t)(uintptr_t)&marker;
    void *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED)
        return -1;
    a->mmap = (uint64_t)(uintptr_t)m;
    a->main_fn = (uint64_t)(uintptr_t)&collect;
    const uint8_t *r = (const uint8_t *)(uintptr_t)
        getauxval(AT_RANDOM);
    if (!r)
        return -1;
    memcpy(a->at_random, r, 16);
    return 0;
}

static int all_zero(const uint8_t *p, int n)
{
    for (int i = 0; i < n; i++)
        if (p[i])
            return 0;
    return 1;
}

int main(int argc, char **argv)
{
    musl_app_name = "musl-hardening";
    if (argc >= 3 && strcmp(argv[1], "child") == 0) {
        struct addrs a;
        if (collect(&a) != 0)
            return 98;
        int fd = atoi(argv[2]);
        if (write(fd, &a, sizeof(a)) != (ssize_t)sizeof(a))
            return 98;
        return 0;
    }

    /* Randomness: distinct, non-degenerate, every source. */
    uint8_t g1[64], g2[64], dev_r[32], dev_u[32];
    CHECK(getrandom(g1, sizeof(g1), 0) == (ssize_t)sizeof(g1), 1);
    CHECK(getrandom(g2, sizeof(g2), GRND_NONBLOCK) ==
          (ssize_t)sizeof(g2), 2);
    CHECK(memcmp(g1, g2, sizeof(g1)) != 0, 3);
    CHECK(!all_zero(g1, 64) && !all_zero(g2, 64), 4);
    int fd = open("/dev/urandom", O_RDONLY);
    CHECK(fd >= 0 && read(fd, dev_u, 32) == 32, 5);
    close(fd);
    fd = open("/dev/random", O_RDONLY);
    CHECK(fd >= 0 && read(fd, dev_r, 32) == 32, 6);
    close(fd);
    CHECK(memcmp(dev_u, dev_r, 32) != 0, 7);
    CHECK(memcmp(dev_u, g1, 32) != 0, 8);

    /* Placement inside the declared windows. */
    struct addrs me;
    CHECK(collect(&me) == 0, 9);
    CHECK(me.stack <= STACK_TOP_MAX &&
          me.stack > STACK_TOP_MAX - (1ULL << 30) - 65536, 10);
    CHECK(me.mmap >= MMAP_ARENA_MIN && me.mmap < MMAP_ARENA_MAX &&
          (me.mmap & 4095) == 0, 11);
    CHECK(me.main_fn >= PIE_MIN && me.main_fn < PIE_MAX, 12);
    CHECK(!all_zero(me.at_random, 16), 13);
    printf("HARDENING-ADDR stack=%llx mmap=%llx main=%llx\n",
           (unsigned long long)me.stack,
           (unsigned long long)me.mmap,
           (unsigned long long)me.main_fn);
    fflush(stdout);

    /* Hostile pointers: EFAULT, never a kernel fault. */
    void *kernel_va = (void *)(uintptr_t)0xFFFF800000000000ULL;
    void *unmapped = (void *)(uintptr_t)0x10000ULL;
    uint8_t buf[16];
    errno = 0;
    CHECK(syscall(SYS_getrandom, kernel_va, 16, 0) == -1 &&
          errno == EFAULT, 14);
    errno = 0;
    CHECK(syscall(SYS_getrandom, unmapped, 16, 0) == -1 &&
          errno == EFAULT, 15);
    errno = 0;
    CHECK(write(1, kernel_va, 8) == -1 && errno == EFAULT, 16);
    errno = 0;
    CHECK(write(1, unmapped, 8) == -1 && errno == EFAULT, 17);
    fd = open("/dev/zero", O_RDONLY);
    CHECK(fd >= 0, 18);
    errno = 0;
    CHECK(read(fd, (void *)(uintptr_t)me.main_fn, 8) == -1 &&
          errno == EFAULT, 19); /* RO text destination */
    close(fd);
    errno = 0;
    CHECK(syscall(SYS_getrandom, buf, 16, 0x8000) == -1 &&
          errno == EINVAL, 20); /* unknown flag */

    /* ASLR across exec: same binary, fresh placement. */
    int pipefd[2];
    CHECK(pipe(pipefd) == 0, 21);
    pid_t pid = fork();
    CHECK(pid >= 0, 22);
    if (pid == 0) {
        char fdstr[16];
        snprintf(fdstr, sizeof(fdstr), "%d", pipefd[1]);
        char *cargv[] = {"musl-hardening", "child", fdstr, NULL};
        execve("/bin/musl-hardening", cargv, environ);
        _exit(97);
    }
    close(pipefd[1]);
    struct addrs child;
    ssize_t got = 0;
    while (got < (ssize_t)sizeof(child)) {
        ssize_t r = read(pipefd[0], (char *)&child + got,
                         sizeof(child) - (size_t)got);
        if (r <= 0)
            break;
        got += r;
    }
    close(pipefd[0]);
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid, 23);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, 24);
    CHECK(got == (ssize_t)sizeof(child), 25);
    CHECK(child.stack != me.stack, 26);
    CHECK(child.mmap != me.mmap, 27);
    CHECK(child.main_fn != me.main_fn, 28);
    CHECK(memcmp(child.at_random, me.at_random, 16) != 0, 29);
    printf("HARDENING-ADDR-CHILD stack=%llx mmap=%llx main=%llx\n",
           (unsigned long long)child.stack,
           (unsigned long long)child.mmap,
           (unsigned long long)child.main_fn);
    fflush(stdout);

    printf("MUSL-HARDENING-OK\n");
    fflush(stdout);
    return 56;
}
