/* permtest — permission enforcement check (M5).
 *
 * The kernel selftest creates /etc/secret owned by root with mode
 * 0600, then spawns this program as an unprivileged uid. Opening
 * the file read-only must be refused with -TUSHI_EACCES:
 *   PERM-DENIED-OK, exit 0  — enforcement works
 *   PERM-FAIL,      exit 1  — open succeeded (content is printed)
 *   PERM-FAIL,      exit 2  — any other error */
#include "tushi.h"

int main(int argc, char **argv, char **envp)
{
    (void)argc;
    (void)argv;
    (void)envp;
    int64_t fd = open("/etc/secret", TUSHI_OPEN_READ_ONLY);
    if (fd == -TUSHI_EACCES) {
        printf("PERM-DENIED-OK\n");
        return 0;
    }
    if (fd < 0) {
        printf("PERM-FAIL\n");
        return 2;
    }
    char buf[256];
    int64_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0)
        write(TUSHI_STDOUT, buf, (uint64_t)n);
    close(fd);
    printf("PERM-FAIL\n");
    return 1;
}
