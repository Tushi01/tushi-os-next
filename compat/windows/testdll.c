/* testdll.dll: our second test DLL (M11 fase 5), loaded at
 * runtime with LoadLibraryA.  Proves DllMain attach/detach,
 * implicit TLS (.tls directory with template + callback) and
 * named exports resolved through GetProcAddress.
 * Imports kernel32 (WriteFile/GetStdHandle) so recursive DLL
 * import resolution is exercised too. */
#include "win32.h"

/* Section-group ordering puts the start marker first and the
 * thread variable inside the template (offset 4). */
__declspec(allocate(".tls$AAA")) char __tls_start_marker = 0;
__declspec(allocate(".tls$BBB")) __declspec(thread)
    int g_tls_value = 0x1234;
__declspec(allocate(".tls$ZZZ")) char __tls_end_marker = 0;
unsigned long _tls_index;

static int g_attach_count;
static int g_detach_count;
static int g_callback_count;

static void tls_callback(HINSTANCE h, DWORD reason, LPVOID reserved)
{
    (void)h; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
        g_callback_count++;
}
/* Callback array: single entry + NULL terminator. */
__declspec(allocate(".CRT$XLB")) void *g_tls_cb = (void *)tls_callback;
__declspec(allocate(".CRT$XLC")) void *g_tls_cb_end = NULL;

struct tls_directory {
    void *start;
    void *end;
    unsigned long *index;
    void **callbacks;
    unsigned long zero_fill;
    unsigned long characteristics;
};
struct tls_directory _tls_used = {
    &__tls_start_marker, &__tls_end_marker, &_tls_index,
    &g_tls_cb, 0, 0
};

__declspec(dllexport) int TestAdd(int a, int b) { return a + b; }
__declspec(dllexport) int TestAttachCount(void) { return g_attach_count; }
__declspec(dllexport) int TestDetachCount(void) { return g_detach_count; }
__declspec(dllexport) int TestCallbackCount(void)
{
    return g_callback_count;
}
__declspec(dllexport) int TestTlsValue(void) { return g_tls_value; }
__declspec(dllexport) void TestTlsSet(int v) { g_tls_value = v; }

BOOL DllEntry(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpReserved)
{
    (void)hinstDLL; (void)lpReserved;
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_attach_count++;
        DWORD written = 0;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),
                  "TESTDLL-ATTACH\n", 15, &written, NULL);
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        g_detach_count++;
        DWORD written = 0;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),
                  "TESTDLL-DETACH\n", 15, &written, NULL);
    }
    return TRUE;
}
