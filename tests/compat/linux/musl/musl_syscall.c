/* musl-syscall: static musl, M13 syscall surface success+error
 * cases via syscall(2) and libc wrappers. Exit 37. */
#define _GNU_SOURCE
#include "musl_common.h"
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <fcntl.h>

int main(void)
{
    musl_app_name = "musl-syscall";
    /* sched_getaffinity: CPU 0 mask */
    cpu_set_t set;
    CPU_ZERO(&set);
    CHECK(sched_getaffinity(0, sizeof(set), &set) == 0, 1);
    CHECK(CPU_ISSET(0, &set) && CPU_COUNT(&set) == 1, 2);
    /* membarrier QUERY: no expedited commands (honest 0);
     * PRIVATE_EXPEDITED unsupported -> EINVAL */
    long r = syscall(SYS_membarrier, 0, 0, 0);
    CHECK(r == 0, 3);
    errno = 0;
    r = syscall(SYS_membarrier, 1, 0, 0);
    CHECK(r == -1 && errno == EINVAL, 4);
    /* rseq / clone3: honest ENOSYS, callers fall back */
    errno = 0;
    r = syscall(334, NULL, 0, 0, 0);
    CHECK(r == -1 && errno == ENOSYS, 5);
    errno = 0;
    r = syscall(435, NULL, 0);
    CHECK(r == -1 && errno == ENOSYS, 6);
    /* robust list: musl registers it only for new threads;
     * register our own head and read it back */
    static char robust_head[24];
    r = syscall(SYS_set_robust_list, robust_head, 24);
    CHECK(r == 0, 7);
    void *head = NULL;
    size_t len = 0;
    r = syscall(SYS_get_robust_list, 0, &head, &len);
    CHECK(r == 0 && head == robust_head && len == 24, 26);
    errno = 0;
    r = syscall(SYS_set_robust_list, head, 16);
    CHECK(r == -1 && errno == EINVAL, 8);
    /* MAP_FIXED over a PROT_NONE reservation (ld-musl shape) */
    char *reserve = mmap(NULL, 3 * 4096, PROT_NONE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(reserve != MAP_FAILED, 9);
    char *fixed = mmap(reserve + 4096, 4096,
                       PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
                       -1, 0);
    CHECK(fixed == reserve + 4096, 10);
    fixed[0] = 'x';
    CHECK(fixed[0] == 'x', 11);
    /* MAP_FIXED_NOREPLACE over mapped page: EEXIST */
    errno = 0;
    void *nr = mmap(fixed, 4096, PROT_READ,
                    MAP_PRIVATE | MAP_ANONYMOUS |
                        MAP_FIXED_NOREPLACE, -1, 0);
    CHECK(nr == MAP_FAILED && errno == EEXIST, 12);
    /* MAP_SHARED: honest ENOSYS (declared limit) */
    errno = 0;
    void *sh = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                    MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    CHECK(sh == MAP_FAILED && errno == ENOSYS, 13);
    /* madvise MADV_FREE zeroes (stronger than required) */
    fixed[1] = 'y';
    CHECK(madvise(fixed, 4096, MADV_FREE) == 0, 14);
    CHECK(fixed[0] == 0 && fixed[1] == 0, 15);
    errno = 0;
    CHECK(madvise(fixed, 4096, 999) == -1 && errno == EINVAL, 16);
    CHECK(munmap(reserve, 3 * 4096) == 0, 17);
    /* prlimit: lower NOFILE soft, EMFILE at the limit, restore */
    struct rlimit rl;
    CHECK(getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur == 32,
          18);
    struct rlimit low = {5, rl.rlim_max};
    CHECK(setrlimit(RLIMIT_NOFILE, &low) == 0, 19);
    int f1 = open("/etc/motd", O_RDONLY);
    int f2 = open("/etc/motd", O_RDONLY);
    CHECK(f1 == 3 && f2 == 4, 20);
    errno = 0;
    int f3 = open("/etc/motd", O_RDONLY);
    CHECK(f3 == -1 && errno == EMFILE, 21);
    close(f1);
    close(f2);
    CHECK(setrlimit(RLIMIT_NOFILE, &rl) == 0, 22);
    /* soft above hard: EINVAL; raising hard unprivileged: EPERM */
    struct rlimit bad = {64, 32};
    errno = 0;
    CHECK(setrlimit(RLIMIT_NOFILE, &bad) == -1 &&
          errno == EINVAL, 23);
    struct rlimit raise_hard = {32, 64};
    errno = 0;
    CHECK(setrlimit(RLIMIT_NOFILE, &raise_hard) == -1 &&
          (errno == EPERM || errno == EINVAL), 24);
    /* getcpu via syscall: CPU 0 */
    unsigned cpu = 99, node = 99;
    r = syscall(SYS_getcpu, &cpu, &node, NULL);
    CHECK(r == 0 && cpu == 0 && node == 0, 25);
    printf("MUSL-SYSCALL-OK\n");
    return 37;
}
