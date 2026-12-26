/* libglibctest.so: shared object built with the host gcc
 * against host glibc, dlopen()ed by glibc-dlopen (exit 54).
 * Proves ld-linux runtime loading of a fresh module: ctor,
 * __thread TLS allocated for a dlopened object, exported
 * function + data symbols. Installed in the image at
 * /lib/x86_64-linux-gnu/libglibctest.so (trusted dir). */
static int ctor_flag;
static __thread int tls_counter;

int glibctest_counter = 7;

__attribute__((constructor)) static void glibctest_ctor(void)
{
    ctor_flag = 1;
}

int glibctest_add(int a, int b)
{
    return a + b;
}

int glibctest_ctor_ran(void)
{
    return ctor_flag;
}

int glibctest_tls_bump(void)
{
    return ++tls_counter;
}
