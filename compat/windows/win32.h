/* Tushi OS NEXT: minimal Win32 surface, written from the public
 * Win32 API documentation.  Only the types, constants and functions
 * our kernel32.dll implements (M6) are declared; this is not a
 * general windows.h replacement.
 *
 * Build kernel32.dll with -DTUSHI_WIN32_BUILD so declarations become
 * dllexport; applications including this header get dllimport.
 */
#ifndef TUSHI_COMPAT_WINDOWS_WIN32_H
#define TUSHI_COMPAT_WINDOWS_WIN32_H

#include <stdint.h>
#include <stddef.h>

#ifdef TUSHI_WIN32_BUILD
#define WIN32API __declspec(dllexport)
#else
#define WIN32API __declspec(dllimport)
#endif

typedef int BOOL;
typedef unsigned char BYTE;
typedef uint16_t WORD;
typedef uint32_t DWORD;
typedef uint32_t UINT;
typedef int32_t INT;
typedef int32_t LONG;
typedef uint32_t ULONG;
typedef int64_t LONGLONG;
typedef uint64_t ULONGLONG;
typedef size_t SIZE_T;
typedef uintptr_t ULONG_PTR;
typedef uintptr_t DWORD_PTR;
typedef intptr_t LONG_PTR;
typedef char CHAR;
typedef uint16_t WCHAR;
typedef void *HANDLE;
typedef void *HMODULE;
typedef void *HINSTANCE;
typedef void *LPVOID;
typedef const void *LPCVOID;
typedef char *LPSTR;
typedef const char *LPCSTR;
typedef WCHAR *LPWSTR;
typedef const WCHAR *LPCWSTR;
typedef DWORD *LPDWORD;
typedef HANDLE *PHANDLE;
typedef void *LPSECURITY_ATTRIBUTES; /* ignored by our kernel32 */
typedef void *LPOVERLAPPED;          /* must be NULL (unsupported) */

#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#ifndef NULL
#define NULL ((void *)0)
#endif

#define INVALID_HANDLE_VALUE ((HANDLE)(LONG_PTR)-1)

#define STD_INPUT_HANDLE  ((DWORD)-10)
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define STD_ERROR_HANDLE  ((DWORD)-12)

/* CreateFileA access / sharing / disposition / flags. */
#define GENERIC_READ    0x80000000u
#define GENERIC_WRITE   0x40000000u
#define GENERIC_ALL     0x10000000u
#define FILE_SHARE_READ   0x00000001u
#define FILE_SHARE_WRITE  0x00000002u
#define FILE_SHARE_DELETE 0x00000004u
#define CREATE_NEW        1u
#define CREATE_ALWAYS     2u
#define OPEN_EXISTING     3u
#define OPEN_ALWAYS       4u
#define TRUNCATE_EXISTING 5u
#define FILE_ATTRIBUTE_NORMAL 0x00000080u

/* VirtualAlloc / VirtualFree. */
#define MEM_COMMIT   0x00001000u
#define MEM_RESERVE  0x00002000u
#define MEM_DECOMMIT 0x00004000u
#define MEM_RELEASE  0x00008000u
#define PAGE_NOACCESS          0x01u
#define PAGE_READONLY          0x02u
#define PAGE_READWRITE         0x04u
#define PAGE_WRITECOPY         0x08u
#define PAGE_EXECUTE           0x10u
#define PAGE_EXECUTE_READ      0x20u
#define PAGE_EXECUTE_READWRITE 0x40u
#define PAGE_EXECUTE_WRITECOPY 0x80u
#define PAGE_GUARD             0x100u

/* HeapAlloc flags. */
#define HEAP_ZERO_MEMORY             0x00000008u
#define HEAP_GENERATE_EXCEPTIONS     0x00000004u
#define HEAP_NO_SERIALIZE            0x00000001u

/* Error codes returned through GetLastError (subset we produce). */
#define ERROR_SUCCESS            0u
#define ERROR_FILE_NOT_FOUND     2u
#define ERROR_PATH_NOT_FOUND     3u
#define ERROR_ACCESS_DENIED      5u
#define ERROR_INVALID_HANDLE     6u
#define ERROR_NOT_ENOUGH_MEMORY  8u
#define ERROR_INVALID_PARAMETER  87u
#define ERROR_FILE_EXISTS        80u
#define ERROR_ALREADY_EXISTS     183u
#define ERROR_INVALID_NAME       123u
#define ERROR_BAD_NET_NAME       53u
#define ERROR_DISK_FULL          112u
#define ERROR_NOACCESS           998u
#define ERROR_GEN_FAILURE        31u

/* Loader contract (M6): the kernel builds a TEB/PEB pair and points
 * GS at the TEB before jumping to the entry point.
 *   TEB+0x30  Self pointer
 *   TEB+0x60  ProcessEnvironmentBlock pointer
 *   TEB+0x68  LastErrorValue (DWORD)
 *   PEB+0x10  ImageBaseAddress
 *   PEB+0x20  ProcessParameters pointer
 *   PEB+0x30  ProcessHeap: base of a zeroed 64 KiB heap arena
 * kernel32.dll relies on exactly this and nothing else. */
#define TUSHI_TEB_SELF_OFFSET        0x30u
#define TUSHI_TEB_PEB_OFFSET         0x60u
#define TUSHI_TEB_LAST_ERROR_OFFSET  0x68u
#define TUSHI_PEB_IMAGE_BASE_OFFSET  0x10u
#define TUSHI_PEB_PARAMS_OFFSET      0x20u
#define TUSHI_PEB_PROCESS_HEAP_OFFSET 0x30u
#define TUSHI_WIN_HEAP_SIZE          65536u

WIN32API HANDLE GetStdHandle(DWORD nStdHandle);
WIN32API BOOL WriteFile(HANDLE hFile, LPCVOID lpBuffer,
                        DWORD nNumberOfBytesToWrite,
                        LPDWORD lpNumberOfBytesWritten,
                        LPOVERLAPPED lpOverlapped);
WIN32API BOOL ReadFile(HANDLE hFile, LPVOID lpBuffer,
                       DWORD nNumberOfBytesToRead,
                       LPDWORD lpNumberOfBytesRead,
                       LPOVERLAPPED lpOverlapped);
WIN32API BOOL WriteConsoleA(HANDLE hConsoleOutput, const void *lpBuffer,
                            DWORD nNumberOfCharsToWrite,
                            LPDWORD lpNumberOfCharsWritten,
                            LPVOID lpReserved);
WIN32API void ExitProcess(UINT uExitCode);
WIN32API DWORD GetTickCount(void);
WIN32API HANDLE GetProcessHeap(void);
WIN32API LPVOID HeapAlloc(HANDLE hHeap, DWORD dwFlags, SIZE_T dwBytes);
WIN32API BOOL HeapFree(HANDLE hHeap, DWORD dwFlags, LPVOID lpMem);
WIN32API HANDLE CreateFileA(LPCSTR lpFileName, DWORD dwDesiredAccess,
                            DWORD dwShareMode,
                            LPSECURITY_ATTRIBUTES lpSecurityAttributes,
                            DWORD dwCreationDisposition,
                            DWORD dwFlagsAndAttributes,
                            HANDLE hTemplateFile);
WIN32API BOOL CloseHandle(HANDLE hObject);
WIN32API DWORD GetLastError(void);
WIN32API void SetLastError(DWORD dwErrCode);
WIN32API LPVOID VirtualAlloc(LPVOID lpAddress, SIZE_T dwSize,
                             DWORD flAllocationType, DWORD flProtect);
WIN32API BOOL VirtualFree(LPVOID lpAddress, SIZE_T dwSize,
                          DWORD dwFreeType);
WIN32API DWORD GetCurrentProcessId(void);


/* ---- M11 fase 5: loader, TLS, threads ---- */
#define DLL_PROCESS_DETACH 0u
#define DLL_PROCESS_ATTACH 1u
#define DLL_THREAD_ATTACH  2u
#define DLL_THREAD_DETACH  3u
#define TLS_OUT_OF_INDEXES 0xffffffffu
#define INFINITE 0xffffffffu
#define WAIT_OBJECT_0 0u
#define WAIT_TIMEOUT 0x102u
#define WAIT_FAILED 0xffffffffu
#define STILL_ACTIVE 259u
#define ERROR_MOD_NOT_FOUND 126u
#define ERROR_PROC_NOT_FOUND 127u
#define ERROR_DLL_INIT_FAILED 1114u
#define WINAPI
typedef DWORD (*LPTHREAD_START_ROUTINE)(LPVOID lpParameter);
typedef void *FARPROC;

WIN32API HMODULE LoadLibraryA(LPCSTR lpLibFileName);
WIN32API BOOL FreeLibrary(HMODULE hLibModule);
WIN32API HMODULE GetModuleHandleA(LPCSTR lpModuleName);
WIN32API FARPROC GetProcAddress(HMODULE hModule, LPCSTR lpProcName);
WIN32API DWORD TlsAlloc(void);
WIN32API BOOL TlsFree(DWORD dwTlsIndex);
WIN32API LPVOID TlsGetValue(DWORD dwTlsIndex);
WIN32API BOOL TlsSetValue(DWORD dwTlsIndex, LPVOID lpTlsValue);
WIN32API HANDLE CreateThread(LPSECURITY_ATTRIBUTES lpThreadAttributes,
                             SIZE_T dwStackSize,
                             LPTHREAD_START_ROUTINE lpStartAddress,
                             LPVOID lpParameter, DWORD dwCreationFlags,
                             LPDWORD lpThreadId);
WIN32API void ExitThread(DWORD dwExitCode);
WIN32API DWORD GetCurrentThreadId(void);
WIN32API DWORD WaitForSingleObject(HANDLE hHandle, DWORD dwMilliseconds);
WIN32API BOOL GetExitCodeThread(HANDLE hThread, LPDWORD lpExitCode);
WIN32API void Sleep(DWORD dwMilliseconds);

#endif /* TUSHI_COMPAT_WINDOWS_WIN32_H */
