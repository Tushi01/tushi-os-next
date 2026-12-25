/* win-posix.exe: named Windows app proving the M11 fase 5
 * surface — LoadLibrary/FreeLibrary with refcount and DllMain,
 * GetModuleHandle/GetProcAddress, implicit + explicit TLS,
 * CreateThread/WaitForSingleObject.  Exit 21 on success;
 * WINPOSIX-FAIL <n> otherwise. */
#include "win32.h"

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void put(const char *s)
{
    DWORD w = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)slen(s), &w,
              NULL);
}
static void fail(int n)
{
    char buf[20] = "WINPOSIX-FAIL ";
    int i = 14;
    if (n >= 10) buf[i++] = (char)('0' + n / 10);
    buf[i++] = (char)('0' + n % 10);
    buf[i++] = '\n';
    DWORD w = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), buf, (DWORD)i, &w, NULL);
    ExitProcess((UINT)n);
}
#define CHECK(cond, n) do { if (!(cond)) fail(n); } while (0)

typedef int (*test_add_fn)(int, int);
typedef int (*test_int_fn)(void);
typedef void (*test_set_fn)(int);

static volatile LONG g_thread_ran;
static DWORD g_tls_index_main;
static DWORD WINAPI thread_fn(LPVOID param)
{
    if ((ULONG_PTR)param != 0x55)
        return 5;
    if (GetCurrentThreadId() == 0)
        return 6;
    /* Explicit TLS value is per-thread: main set 0x99, we see NULL. */
    if (TlsGetValue(g_tls_index_main) != NULL)
        return 7;
    if (!TlsSetValue(g_tls_index_main, (LPVOID)0x66))
        return 8;
    if (TlsGetValue(g_tls_index_main) != (LPVOID)0x66)
        return 9;
    g_thread_ran = 1;
    return 77;
}

void _start(void)
{
    /* GetModuleHandle: exe + already-loaded kernel32. */
    HMODULE exe = GetModuleHandleA(NULL);
    CHECK(exe != NULL, 1);
    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    CHECK(k32 != NULL, 2);
    CHECK(GetModuleHandleA("nope.dll") == NULL, 3);
    CHECK(GetLastError() == ERROR_MOD_NOT_FOUND, 4);
    FARPROC wf = GetProcAddress(k32, "WriteFile");
    CHECK(wf != NULL, 5);
    CHECK(GetProcAddress(k32, "NoSuchExport") == NULL, 6);
    CHECK(GetLastError() == ERROR_PROC_NOT_FOUND, 7);
    put("WIN-MODULE-OK\n");

    /* LoadLibrary testdll twice: same base, DllMain once. */
    HMODULE dll = LoadLibraryA("testdll.dll");
    CHECK(dll != NULL, 8);
    HMODULE dll2 = LoadLibraryA("testdll");
    CHECK(dll2 == dll, 9);
    test_add_fn add = (test_add_fn)GetProcAddress(dll, "TestAdd");
    test_int_fn attach =
        (test_int_fn)GetProcAddress(dll, "TestAttachCount");
    test_int_fn cb = (test_int_fn)GetProcAddress(dll, "TestCallbackCount");
    test_int_fn tlsv = (test_int_fn)GetProcAddress(dll, "TestTlsValue");
    test_set_fn tlss = (test_set_fn)GetProcAddress(dll, "TestTlsSet");
    CHECK(add && attach && cb && tlsv && tlss, 10);
    CHECK(add(20, 22) == 42, 11);
    CHECK(attach() == 1, 12);
    CHECK(cb() == 1, 13);
    CHECK(tlsv() == 0x1234, 14); /* implicit TLS template */
    tlss(0x4321);
    CHECK(tlsv() == 0x4321, 15);
    put("WIN-LOADLIBRARY-OK\n");

    /* Explicit TLS on the main thread. */
    g_tls_index_main = TlsAlloc();
    CHECK(g_tls_index_main != TLS_OUT_OF_INDEXES, 16);
    CHECK(TlsGetValue(g_tls_index_main) == NULL, 17);
    CHECK(TlsSetValue(g_tls_index_main, (LPVOID)0x99), 18);
    CHECK(TlsGetValue(g_tls_index_main) == (LPVOID)0x99, 19);

    /* CreateThread + WaitForSingleObject + exit code. */
    DWORD tid = 0;
    HANDLE th = CreateThread(NULL, 0, thread_fn, (LPVOID)0x55, 0,
                             &tid);
    CHECK(th != NULL && tid != 0, 20);
    CHECK(tid != GetCurrentThreadId(), 21);
    CHECK(WaitForSingleObject(th, INFINITE) == WAIT_OBJECT_0, 22);
    DWORD code = 0;
    CHECK(GetExitCodeThread(th, &code) && code == 77, 23);
    CHECK(g_thread_ran == 1, 24);
    CHECK(TlsGetValue(g_tls_index_main) == (LPVOID)0x99, 25);
    CHECK(CloseHandle(th), 26);
    put("WIN-THREAD-OK\n");

    CHECK(TlsFree(g_tls_index_main), 27);
    CHECK(!TlsSetValue(g_tls_index_main, NULL), 28);

    /* FreeLibrary once: still loaded (refcount 2 -> 1). */
    CHECK(FreeLibrary(dll), 29);
    CHECK(add(1, 1) == 2, 30);
    CHECK(GetModuleHandleA("testdll.dll") == dll, 31);
    /* Final free: detach runs, module unmapped, lookup fails. */
    CHECK(FreeLibrary(dll2), 32);
    CHECK(GetModuleHandleA("testdll.dll") == NULL, 33);
    CHECK(LoadLibraryA("missing.dll") == NULL, 34);
    CHECK(GetLastError() == ERROR_MOD_NOT_FOUND, 35);
    put("WIN-POSIX-APP-OK\n");
    ExitProcess(21);
}
