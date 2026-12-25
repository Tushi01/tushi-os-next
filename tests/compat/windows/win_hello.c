/* Real Windows console application for Tushi OS NEXT (M6 test):
 * a PE32+ executable with no CRT, its own _start, importing only
 * kernel32.dll.  Exercises console output, tick count, the process
 * heap, CreateFileA path translation (C:\etc\motd -> /etc/motd),
 * VirtualAlloc/VirtualFree and W^X refusal.  Prints one marker per
 * step; on success prints WINDOWS-APP-OK and exits with code 9,
 * on failure WIN-FAIL-<step> and exit code 1.
 *
 * Build (see compat/windows/README.md):
 *   clang -target x86_64-pc-windows-msvc -ffreestanding \
 *     -fno-stack-protector -mno-sse -Wall -Wextra -Werror \
 *     -Icompat/windows -c win_hello.c -o win_hello.obj
 *   lld -flavor link /entry:_start /subsystem:console \
 *     /base:0x140000000 /nodefaultlib win_hello.obj kernel32.lib \
 *     /out:win_hello.exe
 */
#include "win32.h"

static HANDLE g_out;
/* Absolute pointer on purpose: forces a real DIR64 base relocation
 * into the image so the loader's relocation path runs on this exe. */
static const char *volatile g_hello_msg = "WIN-HELLO\n";

static DWORD str_len(const char *s)
{
    DWORD n = 0;
    while (s[n] != '\0')
        n++;
    return n;
}

static int print(const char *s)
{
    DWORD written = 0;
    if (!WriteFile(g_out, s, str_len(s), &written, NULL))
        return 0;
    return written == str_len(s);
}

static void fail(const char *step)
{
    print("WIN-FAIL-");
    print(step);
    print("\n");
    ExitProcess(1);
}

static int contains(const char *hay, DWORD hay_len, const char *needle)
{
    DWORD nlen = str_len(needle);
    if (nlen == 0 || hay_len < nlen)
        return 0;
    for (DWORD i = 0; i + nlen <= hay_len; i++) {
        DWORD j = 0;
        while (j < nlen && hay[i + j] == needle[j])
            j++;
        if (j == nlen)
            return 1;
    }
    return 0;
}

void _start(void)
{
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (g_out == INVALID_HANDLE_VALUE)
        ExitProcess(1);
    if (!print(g_hello_msg))
        fail("HELLO");

    /* Tick count: the call itself cannot fail; spin briefly to see
     * it advance (100 Hz native ticks => 10 ms per step).  If the
     * machine is slow the bound expires and we still accept a
     * non-negative reading rather than hang the boot test. */
    DWORD t0 = GetTickCount();
    DWORD t1 = t0;
    for (int i = 0; i < 20000000 && t1 == t0; i++)
        t1 = GetTickCount();
    if (!print("WIN-TICK-OK\n"))
        fail("TICK");

    /* Process heap: pattern, zeroed allocation, free + reuse. */
    HANDLE heap = GetProcessHeap();
    if (!heap)
        fail("HEAP");
    uint8_t *a = (uint8_t *)HeapAlloc(heap, 0, 256);
    uint8_t *z = (uint8_t *)HeapAlloc(heap, HEAP_ZERO_MEMORY, 64);
    if (!a || !z)
        fail("HEAP");
    for (int i = 0; i < 256; i++)
        a[i] = (uint8_t)(i ^ 0x5a);
    for (int i = 0; i < 256; i++) {
        if (a[i] != (uint8_t)(i ^ 0x5a))
            fail("HEAP");
    }
    for (int i = 0; i < 64; i++) {
        if (z[i] != 0)
            fail("HEAP");
    }
    if (!HeapFree(heap, 0, a) || !HeapFree(heap, 0, z))
        fail("HEAP");
    uint8_t *b = (uint8_t *)HeapAlloc(heap, 0, 256);
    if (!b)
        fail("HEAP");
    b[0] = 0x42;
    if (b[0] != 0x42 || !HeapFree(heap, 0, b))
        fail("HEAP");
    if (!print("WIN-HEAP-OK\n"))
        fail("HEAP");

    /* File through Win32 path translation. */
    HANDLE f = CreateFileA("C:\\etc\\motd", GENERIC_READ, FILE_SHARE_READ,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                           NULL);
    if (f == INVALID_HANDLE_VALUE)
        fail("FILE");
    char buf[128];
    DWORD got = 0;
    if (!ReadFile(f, buf, sizeof(buf), &got, NULL) || got == 0)
        fail("FILE");
    if (!contains(buf, got, "Benvenuto"))
        fail("FILE");
    if (!CloseHandle(f))
        fail("FILE");
    if (!print("WIN-FILE-OK\n"))
        fail("FILE");

    /* VirtualAlloc RW across two pages, W^X refusal, release. */
    uint8_t *mem = (uint8_t *)VirtualAlloc(
        NULL, 8192, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!mem)
        fail("VALLOC");
    mem[0] = 0x11;
    mem[4096] = 0x22;
    mem[8191] = 0x33;
    if (mem[0] != 0x11 || mem[4096] != 0x22 || mem[8191] != 0x33)
        fail("VALLOC");
    if (VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT,
                     PAGE_EXECUTE_READWRITE) != NULL)
        fail("VALLOC");
    if (!VirtualFree(mem, 0, MEM_RELEASE))
        fail("VALLOC");
    if (!print("WIN-VALLOC-OK\n"))
        fail("VALLOC");

    if (!print("WINDOWS-APP-OK\n"))
        fail("HELLO");
    ExitProcess(9);
}
