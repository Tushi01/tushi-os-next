/* hello — native SDK smoke test (M5).
 *
 * Verifies the entry contract end to end: argc/argv, the inherited
 * environment (PATH must be present), the auxv (AT_PAGESZ == 4096)
 * and an anonymous mmap/munmap round-trip. Prints HELLO-OK and
 * MMAP-OK on success; exits 42 when argv[1] is "world" (so the
 * shell selftest can check wait() status propagation), 0 otherwise,
 * and 1 with HELLO-FAIL when any check fails. */
#include "tushi.h"

static int fail(void)
{
    printf("HELLO-FAIL\n");
    return 1;
}

int main(int argc, char **argv, char **envp)
{
    (void)envp; /* environ global carries the same array */
    if (argc < 1 || !argv[0])
        return fail();
    if (!getenv("PATH"))
        return fail();
    if (tushi_auxv_get(TUSHI_AT_PAGESZ, 0) != 4096)
        return fail();

    uint8_t *mem = mmap(8192, TUSHI_PROT_READ | TUSHI_PROT_WRITE);
    if (!mem)
        return fail();
    for (uint64_t i = 0; i < 8192; i++)
        mem[i] = (uint8_t)(i * 31u + 7u);
    for (uint64_t i = 0; i < 8192; i++)
        if (mem[i] != (uint8_t)(i * 31u + 7u))
            return fail();
    if (munmap(mem, 8192) != 0)
        return fail();

    printf("HELLO-OK argc=%d argv1=%s\n", argc,
           argc > 1 ? argv[1] : "-");
    printf("MMAP-OK\n");
    return (argc > 1 && strcmp(argv[1], "world") == 0) ? 42 : 0;
}
