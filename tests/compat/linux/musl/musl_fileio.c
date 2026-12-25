/* musl-fileio: static musl file/dir IO. Exit 32. */
#include "musl_common.h"
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <errno.h>

int main(void)
{
    musl_app_name = "musl-fileio";
    unlink("/home/musltest/data.txt");
    unlink("/home/musltest/renamed.txt");
    rmdir("/home/musltest");
    CHECK(mkdir("/home/musltest", 0755) == 0, 1);
    FILE *f = fopen("/home/musltest/data.txt", "w+");
    CHECK(f != NULL, 2);
    CHECK(fprintf(f, "tushi-musl-%d\n", 1234) > 0, 3);
    CHECK(fflush(f) == 0, 4);
    CHECK(fseek(f, 0, SEEK_SET) == 0, 5);
    char buf[64] = {0};
    CHECK(fgets(buf, sizeof(buf), f) != NULL, 6);
    CHECK(strcmp(buf, "tushi-musl-1234\n") == 0, 7);
    struct stat st;
    CHECK(fstat(fileno(f), &st) == 0 && st.st_size == 16, 8);
    CHECK(fclose(f) == 0, 9);
    CHECK(stat("/home/musltest/data.txt", &st) == 0 &&
          S_ISREG(st.st_mode), 10);
    CHECK(access("/home/musltest/data.txt", R_OK | W_OK) == 0, 11);
    DIR *d = opendir("/home/musltest");
    CHECK(d != NULL, 12);
    int found = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL)
        if (strcmp(e->d_name, "data.txt") == 0)
            found = 1;
    CHECK(found, 13);
    CHECK(closedir(d) == 0, 14);
    CHECK(rename("/home/musltest/data.txt",
                 "/home/musltest/renamed.txt") == 0, 15);
    CHECK(chdir("/home/musltest") == 0, 16);
    char cwd[128];
    CHECK(getcwd(cwd, sizeof(cwd)) != NULL &&
          strcmp(cwd, "/home/musltest") == 0, 17);
    f = fopen("renamed.txt", "r");
    CHECK(f != NULL, 18);
    CHECK(fread(buf, 1, 5, f) == 5 && memcmp(buf, "tushi", 5) == 0,
          19);
    CHECK(fclose(f) == 0, 20);
    CHECK(chdir("/") == 0, 21);
    CHECK(unlink("/home/musltest/renamed.txt") == 0, 22);
    CHECK(rmdir("/home/musltest") == 0, 23);
    errno = 0;
    CHECK(fopen("/home/musltest/data.txt", "r") == NULL &&
          errno == ENOENT, 24);
    printf("MUSL-FILEIO-OK\n");
    return 32;
}
