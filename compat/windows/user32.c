/* Tushi OS NEXT user32.dll (M11 fase 5): minimal Win32 windowing
 * over the Tushi Desktop compositor protocol (tushi/gui.h).
 * One window per process (declared).  The window is a real
 * compositor window: shm surface + GUI_HELLO, input forwarded
 * by the desktop becomes WM_KEYDOWN/WM_MOUSEMOVE/..., a close
 * request becomes WM_CLOSE, resize becomes WM_SIZE.
 * Drawing uses the native SDK gfx library on the surface. */
#define TUSHI_USER32_BUILD 1
#include "user32.h"
#include "tushi/syscall.h"
#include "tushi/gui.h"
#include "gfx.h"

static int64_t sys4(uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3,
                    uint64_t a4)
{
    int64_t ret;
    register uint64_t r10 __asm__("r10") = a4;
    __asm__ volatile("syscall" : "=a"(ret)
                     : "a"(num), "D"(a1), "S"(a2), "d"(a3), "r"(r10)
                     : "rcx", "r11", "memory");
    return ret;
}
static int64_t sys3(uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return sys4(num, a1, a2, a3, 0);
}

/* compiler helpers (freestanding) */
void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst; const uint8_t *s = src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
    return dst;
}
void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = dst;
    for (size_t i = 0; i < n; i++) d[i] = (uint8_t)c;
    return dst;
}

#define HWND_VALUE ((HWND)(uintptr_t)0x10000)
#define MSG_QUEUE_MAX 32

static WNDPROC g_wndproc;
static char g_class_name[32];
static int g_window_open;
static int g_destroyed;
static int64_t g_desktop_pid;
static gfx_surface_t g_surface;
static int g_paint_pending;
static COLORREF g_text_color = RGB(0, 0, 0);
static MSG g_queue[MSG_QUEUE_MAX];
static int g_q_head, g_q_tail;

static void queue_msg(UINT msg, WPARAM w, LPARAM l)
{
    int next = (g_q_tail + 1) % MSG_QUEUE_MAX;
    if (next == g_q_head)
        return; /* drop on overflow, like a full Win32 queue */
    MSG *m = &g_queue[g_q_tail];
    memset(m, 0, sizeof(*m));
    m->hwnd = HWND_VALUE;
    m->message = msg;
    m->wParam = w;
    m->lParam = l;
    g_q_tail = next;
}
static int dequeue_msg(MSG *out)
{
    if (g_q_head == g_q_tail)
        return 0;
    *out = g_queue[g_q_head];
    g_q_head = (g_q_head + 1) % MSG_QUEUE_MAX;
    return 1;
}

static void gui_send(uint32_t type, int32_t a, int32_t b, int32_t c,
                     int32_t d, const char *text)
{
    tushi_gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    m.a = a; m.b = b; m.c = c; m.d = d;
    if (text) {
        int i = 0;
        while (text[i] && i < 35) {
            m.text[i] = text[i];
            i++;
        }
    }
    for (int i = 0; i < 50; i++) {
        if (sys4(TUSHI_SYS_IPC_TRYSEND, (uint64_t)g_desktop_pid,
                 (uint64_t)(uintptr_t)&m, sizeof(m), 0) >= 0)
            return;
        sys3(TUSHI_SYS_SLEEP, 1, 0, 0);
    }
}

static uint32_t colorref_to_gfx(COLORREF c)
{
    return GFX_RGB(c & 0xff, (c >> 8) & 0xff, (c >> 16) & 0xff);
}

USER32API ATOM RegisterClassA(const WNDCLASSA *lpWndClass)
{
    if (!lpWndClass || !lpWndClass->lpfnWndProc ||
        !lpWndClass->lpszClassName) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    g_wndproc = lpWndClass->lpfnWndProc;
    int i = 0;
    while (lpWndClass->lpszClassName[i] && i < 31) {
        g_class_name[i] = lpWndClass->lpszClassName[i];
        i++;
    }
    g_class_name[i] = '\0';
    return 1;
}

USER32API HWND CreateWindowExA(DWORD dwExStyle, LPCSTR lpClassName,
                               LPCSTR lpWindowName, DWORD dwStyle,
                               int X, int Y, int nWidth, int nHeight,
                               HWND hWndParent, HMENU hMenu,
                               HINSTANCE hInstance, LPVOID lpParam)
{
    (void)dwExStyle; (void)dwStyle; (void)X; (void)Y;
    (void)hWndParent; (void)hMenu; (void)hInstance; (void)lpParam;
    if (!g_wndproc || g_window_open || !lpClassName) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    int same = 1;
    for (int i = 0;; i++) {
        if (lpClassName[i] != g_class_name[i]) { same = 0; break; }
        if (!lpClassName[i]) break;
    }
    if (!same) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    if (nWidth == CW_USEDEFAULT || nWidth < 120) nWidth = 420;
    if (nHeight == CW_USEDEFAULT || nHeight < 80) nHeight = 300;
    g_desktop_pid = sys3(TUSHI_SYS_FB_OWNER, 0, 0, 0);
    if (g_desktop_pid <= 0) {
        SetLastError(ERROR_GEN_FAILURE); /* no display server */
        return NULL;
    }
    tushi_shm_info_t shm;
    int64_t rc = sys3(TUSHI_SYS_SHM_CREATE,
                      (uint64_t)nWidth * (uint64_t)nHeight * 4,
                      (uint64_t)(uintptr_t)&shm, 0);
    if (rc < 0) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    g_surface.pixels = (uint32_t *)(uintptr_t)shm.addr;
    g_surface.w = nWidth;
    g_surface.h = nHeight;
    g_surface.stride = nWidth;
    gui_send(GUI_HELLO, (int32_t)shm.id, nWidth, nHeight, 0,
             lpWindowName ? lpWindowName : "Win32");
    /* Wait for WELCOME; other broadcasts may interleave. */
    for (int tries = 0; tries < 200; tries++) {
        tushi_ipc_msg_t im;
        int64_t sender = sys3(TUSHI_SYS_IPC_RECV_TMO,
                              (uint64_t)(uintptr_t)&im, 10, 0);
        if (sender != g_desktop_pid || im.len < sizeof(tushi_gui_msg_t))
            continue;
        const tushi_gui_msg_t *g = (const tushi_gui_msg_t *)im.data;
        if (g->type == GUI_WELCOME) {
            g_window_open = 1;
            g_destroyed = 0;
            queue_msg(WM_CREATE, 0, 0);
            g_paint_pending = 1;
            return HWND_VALUE;
        }
    }
    SetLastError(ERROR_GEN_FAILURE);
    return NULL;
}

USER32API BOOL ShowWindow(HWND hWnd, int nCmdShow)
{
    if (hWnd != HWND_VALUE || !g_window_open)
        return FALSE;
    if (nCmdShow != SW_HIDE)
        g_paint_pending = 1;
    return TRUE;
}

USER32API BOOL UpdateWindow(HWND hWnd)
{
    if (hWnd != HWND_VALUE || !g_window_open || !g_wndproc)
        return FALSE;
    if (g_paint_pending)
        g_wndproc(hWnd, WM_PAINT, 0, 0);
    return TRUE;
}

USER32API BOOL DestroyWindow(HWND hWnd)
{
    if (hWnd != HWND_VALUE || !g_window_open)
        return FALSE;
    queue_msg(WM_DESTROY, 0, 0);
    gui_send(GUI_BYE, 0, 0, 0, 0, NULL);
    g_window_open = 0;
    g_destroyed = 1;
    return TRUE;
}

USER32API void PostQuitMessage(int nExitCode)
{
    queue_msg(WM_QUIT, (WPARAM)nExitCode, 0);
}

static void translate_gui_event(const tushi_gui_msg_t *g)
{
    switch (g->type) {
    case GUI_EVENT_KEY:
        queue_msg(g->b ? WM_KEYDOWN : WM_KEYUP, (WPARAM)g->a, 0);
        break;
    case GUI_EVENT_MOUSE: {
        LPARAM lp = (LPARAM)((g->b << 16) | (g->a & 0xffff));
        UINT msg = g->d == 1 ? WM_LBUTTONDOWN
                   : g->d == 2 ? WM_LBUTTONUP : WM_MOUSEMOVE;
        queue_msg(msg, (WPARAM)g->c, lp);
        break;
    }
    case GUI_CLOSE_REQ:
        queue_msg(WM_CLOSE, 0, 0);
        break;
    case GUI_FOCUS:
        queue_msg(WM_ACTIVATE, (WPARAM)g->a, 0);
        break;
    case GUI_RESIZE: {
        int32_t w = g->a < 120 ? 120 : g->a;
        int32_t h = g->b < 80 ? 80 : g->b;
        tushi_shm_info_t shm;
        if (sys3(TUSHI_SYS_SHM_CREATE, (uint64_t)w * (uint64_t)h * 4,
                 (uint64_t)(uintptr_t)&shm, 0) >= 0) {
            void *old = g_surface.pixels;
            g_surface.pixels = (uint32_t *)(uintptr_t)shm.addr;
            g_surface.w = w;
            g_surface.h = h;
            g_surface.stride = w;
            gui_send(GUI_SURFACE, (int32_t)shm.id, w, h, 0, NULL);
            sys3(TUSHI_SYS_SHM_UNMAP, (uint64_t)(uintptr_t)old, 0, 0);
        }
        queue_msg(WM_SIZE, 0, (LPARAM)((h << 16) | (w & 0xffff)));
        g_paint_pending = 1;
        break;
    }
    case GUI_THEME:
        g_paint_pending = 1;
        break;
    default:
        break;
    }
}

USER32API BOOL GetMessageA(MSG *lpMsg, HWND hWnd, UINT wMsgFilterMin,
                           UINT wMsgFilterMax)
{
    (void)hWnd; (void)wMsgFilterMin; (void)wMsgFilterMax;
    if (!lpMsg)
        return FALSE;
    for (;;) {
        if (dequeue_msg(lpMsg))
            return lpMsg->message != WM_QUIT;
        if (g_paint_pending && g_window_open) {
            g_paint_pending = 0;
            queue_msg(WM_PAINT, 0, 0);
            continue;
        }
        if (g_destroyed && g_q_head == g_q_tail) {
            /* Destroyed without PostQuitMessage: behave like a
             * quit so message loops terminate (declared). */
            memset(lpMsg, 0, sizeof(*lpMsg));
            lpMsg->hwnd = HWND_VALUE;
            lpMsg->message = WM_QUIT;
            return FALSE;
        }
        tushi_ipc_msg_t im;
        int64_t sender = sys3(TUSHI_SYS_IPC_RECV_TMO,
                              (uint64_t)(uintptr_t)&im, 10, 0);
        if (sender == g_desktop_pid &&
            im.len >= sizeof(tushi_gui_msg_t))
            translate_gui_event((const tushi_gui_msg_t *)im.data);
    }
}

USER32API BOOL TranslateMessage(const MSG *lpMsg)
{
    (void)lpMsg;
    return FALSE; /* no WM_CHAR generation (declared) */
}

USER32API LRESULT DispatchMessageA(const MSG *lpMsg)
{
    if (!lpMsg || !g_wndproc)
        return 0;
    return g_wndproc(lpMsg->hwnd, lpMsg->message, lpMsg->wParam,
                     lpMsg->lParam);
}

USER32API LRESULT DefWindowProcA(HWND hWnd, UINT Msg, WPARAM wParam,
                                 LPARAM lParam)
{
    (void)wParam; (void)lParam;
    if (Msg == WM_CLOSE)
        DestroyWindow(hWnd);
    return 0;
}

USER32API HDC BeginPaint(HWND hWnd, PAINTSTRUCT *lpPaint)
{
    if (hWnd != HWND_VALUE || !lpPaint)
        return NULL;
    memset(lpPaint, 0, sizeof(*lpPaint));
    lpPaint->hdc = hWnd;
    lpPaint->rcPaint.right = g_surface.w;
    lpPaint->rcPaint.bottom = g_surface.h;
    g_paint_pending = 0;
    return hWnd;
}

USER32API BOOL EndPaint(HWND hWnd, const PAINTSTRUCT *lpPaint)
{
    (void)lpPaint;
    if (hWnd != HWND_VALUE)
        return FALSE;
    gui_send(GUI_DAMAGE, 0, 0, 0, 0, NULL);
    return TRUE;
}

USER32API HBRUSH CreateSolidBrush(COLORREF color)
{
    /* Brush handle encodes the color (no GDI object table). */
    return (HBRUSH)(uintptr_t)(0x1000000u | (color & 0xffffffu));
}

USER32API int FillRect(HDC hDC, const RECT *lprc, HBRUSH hbr)
{
    if (hDC != HWND_VALUE || !lprc || !g_surface.pixels)
        return 0;
    COLORREF color = hbr
        ? (COLORREF)((uintptr_t)hbr & 0xffffffu)
        : RGB(255, 255, 255);
    gfx_fill_rect(&g_surface, (int32_t)lprc->left, (int32_t)lprc->top,
                  (int32_t)(lprc->right - lprc->left),
                  (int32_t)(lprc->bottom - lprc->top),
                  colorref_to_gfx(color));
    return 1;
}

USER32API COLORREF SetTextColor(HDC hdc, COLORREF color)
{
    (void)hdc;
    COLORREF old = g_text_color;
    g_text_color = color;
    return old;
}

USER32API BOOL TextOutA(HDC hdc, int x, int y, LPCSTR lpString, int c)
{
    if (hdc != HWND_VALUE || !lpString || !g_surface.pixels)
        return FALSE;
    char buf[64];
    int n = 0;
    while (n < c && n < 63 && lpString[n]) {
        buf[n] = lpString[n];
        n++;
    }
    buf[n] = '\0';
    gfx_draw_text(&g_surface, x, y, buf,
                  colorref_to_gfx(g_text_color), 2);
    return TRUE;
}

USER32API BOOL GetClientRect(HWND hWnd, RECT *lpRect)
{
    if (hWnd != HWND_VALUE || !lpRect)
        return FALSE;
    lpRect->left = 0;
    lpRect->top = 0;
    lpRect->right = g_surface.w;
    lpRect->bottom = g_surface.h;
    return TRUE;
}

BOOL DllEntry(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpReserved);
static void *volatile g_dll_anchor = (void *)DllEntry;
BOOL DllEntry(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpReserved)
{
    (void)hinstDLL; (void)fdwReason; (void)lpReserved;
    (void)g_dll_anchor;
    return TRUE;
}
