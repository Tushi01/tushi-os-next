/* Tushi OS NEXT: minimal user32 surface (M11 fase 5), from the
 * public Win32 API documentation.  One window per process,
 * backed by a real Tushi Desktop compositor window.
 * Build user32.dll with -DTUSHI_USER32_BUILD. */
#ifndef TUSHI_COMPAT_WINDOWS_USER32_H
#define TUSHI_COMPAT_WINDOWS_USER32_H

#include "win32.h"

#ifdef TUSHI_USER32_BUILD
#define USER32API __declspec(dllexport)
#else
#define USER32API __declspec(dllimport)
#endif

typedef void *HWND;
typedef void *HDC;
typedef void *HBRUSH;
typedef void *HMENU;
typedef void *HICON;
typedef void *HCURSOR;
typedef uint16_t ATOM;
typedef uintptr_t WPARAM;
typedef intptr_t LPARAM;
typedef intptr_t LRESULT;
typedef DWORD COLORREF;
typedef LRESULT (*WNDPROC)(HWND, UINT, WPARAM, LPARAM);

typedef struct { LONG x, y; } POINT;
typedef struct { LONG left, top, right, bottom; } RECT;

typedef struct {
    UINT style;
    WNDPROC lpfnWndProc;
    int cbClsExtra;
    int cbWndExtra;
    HINSTANCE hInstance;
    HICON hIcon;
    HCURSOR hCursor;
    HBRUSH hbrBackground;
    LPCSTR lpszMenuName;
    LPCSTR lpszClassName;
} WNDCLASSA;

typedef struct {
    HWND hwnd;
    UINT message;
    WPARAM wParam;
    LPARAM lParam;
    DWORD time;
    POINT pt;
} MSG;

typedef struct {
    HDC hdc;
    BOOL fErase;
    RECT rcPaint;
    BOOL fRestore;
    BOOL fIncUpdate;
    BYTE rgbReserved[32];
} PAINTSTRUCT;

#define WM_CREATE 0x0001u
#define WM_DESTROY 0x0002u
#define WM_SIZE 0x0005u
#define WM_ACTIVATE 0x0006u
#define WM_PAINT 0x000fu
#define WM_CLOSE 0x0010u
#define WM_QUIT 0x0012u
#define WM_KEYDOWN 0x0100u
#define WM_KEYUP 0x0101u
#define WM_MOUSEMOVE 0x0200u
#define WM_LBUTTONDOWN 0x0201u
#define WM_LBUTTONUP 0x0202u

#define WS_OVERLAPPEDWINDOW 0x00cf0000u
#define WS_VISIBLE 0x10000000u
#define CW_USEDEFAULT ((int)0x80000000)
#define SW_HIDE 0
#define SW_SHOW 5
#define RGB(r, g, b) ((COLORREF)((BYTE)(r) | ((WORD)((BYTE)(g)) << 8) | \
                                 ((DWORD)(BYTE)(b) << 16)))

USER32API ATOM RegisterClassA(const WNDCLASSA *lpWndClass);
USER32API HWND CreateWindowExA(DWORD dwExStyle, LPCSTR lpClassName,
                               LPCSTR lpWindowName, DWORD dwStyle,
                               int X, int Y, int nWidth, int nHeight,
                               HWND hWndParent, HMENU hMenu,
                               HINSTANCE hInstance, LPVOID lpParam);
USER32API BOOL ShowWindow(HWND hWnd, int nCmdShow);
USER32API BOOL UpdateWindow(HWND hWnd);
USER32API BOOL DestroyWindow(HWND hWnd);
USER32API BOOL GetMessageA(MSG *lpMsg, HWND hWnd, UINT wMsgFilterMin,
                           UINT wMsgFilterMax);
USER32API BOOL TranslateMessage(const MSG *lpMsg);
USER32API LRESULT DispatchMessageA(const MSG *lpMsg);
USER32API LRESULT DefWindowProcA(HWND hWnd, UINT Msg, WPARAM wParam,
                                 LPARAM lParam);
USER32API void PostQuitMessage(int nExitCode);
USER32API HDC BeginPaint(HWND hWnd, PAINTSTRUCT *lpPaint);
USER32API BOOL EndPaint(HWND hWnd, const PAINTSTRUCT *lpPaint);
USER32API HBRUSH CreateSolidBrush(COLORREF color);
USER32API int FillRect(HDC hDC, const RECT *lprc, HBRUSH hbr);
USER32API BOOL TextOutA(HDC hdc, int x, int y, LPCSTR lpString, int c);
USER32API COLORREF SetTextColor(HDC hdc, COLORREF color);
USER32API BOOL GetClientRect(HWND hWnd, RECT *lpRect);

#endif
