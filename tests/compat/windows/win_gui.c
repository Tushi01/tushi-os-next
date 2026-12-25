/* win-gui.exe: named Windows GUI app (M11 fase 5).  Registers a
 * window class, creates a real Tushi Desktop window through our
 * user32.dll, paints on WM_PAINT, then closes itself after a
 * few message-loop turns (DestroyWindow + PostQuitMessage) so
 * the boot test can run it unattended.  Exit 22 on success. */
#include "user32.h"

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void put(const char *s)
{
    DWORD w = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)slen(s), &w,
              NULL);
}
static int g_paints;
static int g_created;

static LRESULT WndProc(HWND hwnd, UINT msg, WPARAM wParam,
                       LPARAM lParam)
{
    switch (msg) {
    case WM_CREATE:
        g_created = 1;
        put("WIN-GUI-CREATE\n");
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        FillRect(hdc, &rc, CreateSolidBrush(RGB(20, 40, 80)));
        SetTextColor(hdc, RGB(255, 255, 255));
        TextOutA(hdc, 24, 24, "Hello from Win32", 16);
        EndPaint(hwnd, &ps);
        g_paints++;
        put("WIN-GUI-PAINT\n");
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        put("WIN-GUI-DESTROY\n");
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcA(hwnd, msg, wParam, lParam);
    }
}

void _start(void)
{
    WNDCLASSA wc;
    for (int i = 0; i < (int)sizeof(wc); i++)
        ((char *)&wc)[i] = 0;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "TushiWin32Class";
    if (!RegisterClassA(&wc)) {
        put("WIN-GUI-FAIL register\n");
        ExitProcess(3);
    }
    HWND hwnd = CreateWindowExA(0, "TushiWin32Class", "Win32App",
                                WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                                CW_USEDEFAULT, 420, 300, NULL, NULL,
                                wc.hInstance, NULL);
    if (!hwnd) {
        put("WIN-GUI-FAIL create\n");
        ExitProcess(4);
    }
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    /* Message loop; close ourselves once painted so the boot
     * test needs no input.  A real app would wait for WM_CLOSE
     * from the desktop close button (also handled above). */
    MSG msg;
    int turns = 0;
    while (GetMessageA(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
        if (g_created && g_paints >= 1 && ++turns >= 2)
            DestroyWindow(hwnd);
    }
    if (!g_created || g_paints < 1) {
        put("WIN-GUI-FAIL loop\n");
        ExitProcess(5);
    }
    put("WIN-GUI-APP-OK\n");
    ExitProcess(22);
}
