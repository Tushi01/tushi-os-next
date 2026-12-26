/* glibc-dlopen: dlopen/dlsym/dlclose + NSS files under real
 * glibc. Exit 54. Exercises: dlopen of a locally built shared
 * object by absolute path (ctor, __thread TLS in a dlopened
 * module, dlsym function + data, dladdr, dlclose), dlopen of
 * the system libm.so.6 by soname (trusted-dir search, cos),
 * and NSS "files" lookups: getpwnam/getpwuid/getgrnam parse
 * the real /etc/passwd + /etc/group through the dlopened
 * libnss_files.so.2 (copied from the host at build time). */
#define _GNU_SOURCE
#include "glibc_common.h"
#include <dlfcn.h>
#include <pwd.h>
#include <grp.h>
#include <string.h>
#include <math.h>

int main(void)
{
    glibc_app_name = "glibc-dlopen";

    void *h = dlopen("/lib/x86_64-linux-gnu/libglibctest.so",
                     RTLD_NOW | RTLD_LOCAL);
    if (!h)
        printf("GLIBC-DLOPEN-ERR %s\n", dlerror());
    CHECK(h != NULL, 1);
    int (*add)(int, int) = (int (*)(int, int))dlsym(h,
                                                     "glibctest_add");
    CHECK(add != NULL && add(19, 23) == 42, 2);
    int (*ctor_ran)(void) = (int (*)(void))dlsym(h,
                                                 "glibctest_ctor_ran");
    CHECK(ctor_ran != NULL && ctor_ran() == 1, 3);
    int (*tls_bump)(void) = (int (*)(void))dlsym(h,
                                                 "glibctest_tls_bump");
    CHECK(tls_bump != NULL && tls_bump() == 1 && tls_bump() == 2, 4);
    int *counter = (int *)dlsym(h, "glibctest_counter");
    CHECK(counter != NULL && *counter == 7, 5);
    *counter = 8;
    CHECK(*counter == 8, 6);
    Dl_info info;
    CHECK(dladdr((void *)add, &info) != 0, 7);
    CHECK(info.dli_sname != NULL &&
          strcmp(info.dli_sname, "glibctest_add") == 0, 8);
    CHECK(dlsym(h, "glibctest_no_such_symbol") == NULL, 9);
    CHECK(dlerror() != NULL, 10);
    CHECK(dlclose(h) == 0, 11);

    /* System library by soname through ld-linux trusted dirs. */
    void *m = dlopen("libm.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!m)
        printf("GLIBC-DLOPEN-ERR %s\n", dlerror());
    CHECK(m != NULL, 12);
    double (*cos_fn)(double) = (double (*)(double))dlsym(m, "cos");
    CHECK(cos_fn != NULL, 13);
    double c0 = cos_fn(0.0);
    CHECK(c0 > 0.999999 && c0 < 1.000001, 14);
    CHECK(dlclose(m) == 0, 15);

    /* NSS files: /etc/passwd + /etc/group seeded in the image
     * (root + tushi uid/gid 1000), parsed by libnss_files. */
    struct passwd *pw = getpwnam("tushi");
    CHECK(pw != NULL, 16);
    CHECK(pw->pw_uid == 1000 && pw->pw_gid == 1000, 17);
    CHECK(strcmp(pw->pw_name, "tushi") == 0, 18);
    CHECK(strcmp(pw->pw_dir, "/home") == 0, 19);
    CHECK(strcmp(pw->pw_shell, "/bin/sh") == 0, 20);
    struct passwd *root = getpwuid(0);
    CHECK(root != NULL && strcmp(root->pw_name, "root") == 0, 21);
    CHECK(strcmp(root->pw_dir, "/root") == 0, 22);
    CHECK(getpwnam("no-such-user-tushi") == NULL, 23);
    struct group *gr = getgrnam("tushi");
    CHECK(gr != NULL && gr->gr_gid == 1000, 24);
    CHECK(strcmp(gr->gr_name, "tushi") == 0, 25);
    struct group *gr0 = getgrgid(0);
    CHECK(gr0 != NULL && strcmp(gr0->gr_name, "root") == 0, 26);

    printf("GLIBC-DLOPEN-OK pw=%s uid=%d home=%s\n", pw->pw_name,
           (int)pw->pw_uid, pw->pw_dir);
    fflush(stdout);
    return 54;
}
