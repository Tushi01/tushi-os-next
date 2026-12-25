/* Tushi OS NEXT kernel32.dll (M6): our own minimal Win32 layer over
 * the native Tushi syscall ABI (common/include/tushi/syscall.h).
 *
 * No imports, no CRT: every export is implemented here from the
 * public Win32 API documentation.  Loader contract: GS points at a
 * TEB (Self +0x30, PEB +0x60, LastErrorValue +0x68), PEB+0x30 is a
 * zeroed 64 KiB heap arena, the DLL gets a per-process writable
 * .data/.bss.  Since M11 fase 5 the loader calls DllEntry
 * (DLL_PROCESS_ATTACH) and TLS callbacks before the app entry,
 * LoadLibrary/FreeLibrary run them at runtime, and CreateThread
 * gives real threads.  The heap and VirtualAlloc table are NOT
 * internally locked (declared): concurrent allocation from two
 * threads needs the app's own synchronisation.
 *
 * Handle encoding: standard handles are the Win32 values -10/-11/-12
 * themselves; file handles are native_fd + 0x1000.
 */
#define TUSHI_WIN32_BUILD 1
#include "win32.h"
#include "tushi/syscall.h"

/* ---- compiler runtime helpers (freestanding, no CRT import) ---- */
void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; i++)
        d[i] = s[i];
    return dst;
}
void *memmove(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d < s) {
        for (size_t i = 0; i < n; i++)
            d[i] = s[i];
    } else {
        for (size_t i = n; i > 0; i--)
            d[i - 1] = s[i - 1];
    }
    return dst;
}
void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++)
        d[i] = (uint8_t)c;
    return dst;
}
int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = (const uint8_t *)a;
    const uint8_t *y = (const uint8_t *)b;
    for (size_t i = 0; i < n; i++) {
        if (x[i] != y[i])
            return x[i] < y[i] ? -1 : 1;
    }
    return 0;
}

/* ---- native syscall entry: rax=number, rdi/rsi/rdx/r10 args ---- */
static int64_t sys4(uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3,
                    uint64_t a4)
{
    int64_t ret;
    register uint64_t r10 __asm__("r10") = a4;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(num), "D"(a1), "S"(a2), "d"(a3), "r"(r10)
                     : "rcx", "r11", "memory");
    return ret;
}
static int64_t sys3(uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return sys4(num, a1, a2, a3, 0);
}

/* ---- TEB access through GS (loader contract, see win32.h) ---- */
static uint64_t gs_read64(uint64_t off)
{
    uint64_t v;
    __asm__ volatile("movq %%gs:(%1), %0" : "=r"(v) : "r"(off));
    return v;
}
static uint32_t gs_read32(uint64_t off)
{
    uint32_t v;
    __asm__ volatile("movl %%gs:(%1), %0" : "=r"(v) : "r"(off));
    return v;
}
static void gs_write32(uint64_t off, uint32_t v)
{
    __asm__ volatile("movl %1, %%gs:(%0)" : : "r"(off), "r"(v) : "memory");
}

WIN32API DWORD GetLastError(void)
{
    return gs_read32(TUSHI_TEB_LAST_ERROR_OFFSET);
}
WIN32API void SetLastError(DWORD dwErrCode)
{
    gs_write32(TUSHI_TEB_LAST_ERROR_OFFSET, dwErrCode);
}

/* Map a negative native result (-TUSHI_E*) to a Win32 error and
 * store it as the last error. */
static DWORD map_error(int64_t native_ret)
{
    DWORD err;
    switch ((int)-native_ret) {
    case TUSHI_ENOENT: err = ERROR_FILE_NOT_FOUND; break;
    case TUSHI_ENOTDIR: err = ERROR_PATH_NOT_FOUND; break;
    case TUSHI_EACCES:
    case TUSHI_EPERM:
    case TUSHI_EROFS:
    case TUSHI_EISDIR: err = ERROR_ACCESS_DENIED; break;
    case TUSHI_EEXIST: err = ERROR_ALREADY_EXISTS; break;
    case TUSHI_EBADF: err = ERROR_INVALID_HANDLE; break;
    case TUSHI_ENOMEM: err = ERROR_NOT_ENOUGH_MEMORY; break;
    case TUSHI_ENOSPC: err = ERROR_DISK_FULL; break;
    case TUSHI_EFAULT: err = ERROR_NOACCESS; break;
    case TUSHI_EINVAL: err = ERROR_INVALID_PARAMETER; break;
    default: err = ERROR_GEN_FAILURE; break;
    }
    SetLastError(err);
    return err;
}

/* ---- handles ---- */
#define FILE_HANDLE_BASE 0x1000

/* Decode a handle to a native fd.  for_write selects which standard
 * handles are acceptable.  Returns -1 with last error set. */
static int handle_to_fd(HANDLE h, int for_write)
{
    intptr_t v = (intptr_t)h;
    if (v == -10) { /* STD_INPUT_HANDLE */
        if (for_write) {
            SetLastError(ERROR_ACCESS_DENIED);
            return -1;
        }
        return 0;
    }
    if (v == -11 || v == -12) { /* stdout / stderr: one console */
        if (!for_write) {
            SetLastError(ERROR_ACCESS_DENIED);
            return -1;
        }
        return 1;
    }
    if (v >= FILE_HANDLE_BASE && v < FILE_HANDLE_BASE + 1024)
        return (int)(v - FILE_HANDLE_BASE);
    SetLastError(ERROR_INVALID_HANDLE);
    return -1;
}

WIN32API HANDLE GetStdHandle(DWORD nStdHandle)
{
    if (nStdHandle == STD_INPUT_HANDLE || nStdHandle == STD_OUTPUT_HANDLE ||
        nStdHandle == STD_ERROR_HANDLE)
        return (HANDLE)(LONG_PTR)(int32_t)nStdHandle;
    SetLastError(ERROR_INVALID_PARAMETER);
    return INVALID_HANDLE_VALUE;
}

WIN32API BOOL WriteFile(HANDLE hFile, LPCVOID lpBuffer,
                        DWORD nNumberOfBytesToWrite,
                        LPDWORD lpNumberOfBytesWritten,
                        LPOVERLAPPED lpOverlapped)
{
    DWORD written_local = 0;
    if (!lpNumberOfBytesWritten)
        lpNumberOfBytesWritten = &written_local;
    *lpNumberOfBytesWritten = 0;
    if (lpOverlapped) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (nNumberOfBytesToWrite != 0 && !lpBuffer) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    int fd = handle_to_fd(hFile, 1);
    if (fd < 0)
        return FALSE;
    const uint8_t *p = (const uint8_t *)lpBuffer;
    DWORD done = 0;
    while (done < nNumberOfBytesToWrite) {
        uint64_t chunk = nNumberOfBytesToWrite - done;
        if (chunk > TUSHI_SYSCALL_MAX_TRANSFER)
            chunk = TUSHI_SYSCALL_MAX_TRANSFER;
        int64_t rc = sys3(TUSHI_SYS_WRITE, (uint64_t)fd,
                          (uint64_t)(uintptr_t)(p + done), chunk);
        if (rc < 0) {
            *lpNumberOfBytesWritten = done;
            map_error(rc);
            return FALSE;
        }
        if (rc == 0)
            break;
        done += (DWORD)rc;
    }
    *lpNumberOfBytesWritten = done;
    return TRUE;
}

WIN32API BOOL ReadFile(HANDLE hFile, LPVOID lpBuffer,
                       DWORD nNumberOfBytesToRead,
                       LPDWORD lpNumberOfBytesRead,
                       LPOVERLAPPED lpOverlapped)
{
    DWORD read_local = 0;
    if (!lpNumberOfBytesRead)
        lpNumberOfBytesRead = &read_local;
    *lpNumberOfBytesRead = 0;
    if (lpOverlapped) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (nNumberOfBytesToRead != 0 && !lpBuffer) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    int fd = handle_to_fd(hFile, 0);
    if (fd < 0)
        return FALSE;
    uint8_t *p = (uint8_t *)lpBuffer;
    DWORD done = 0;
    while (done < nNumberOfBytesToRead) {
        uint64_t chunk = nNumberOfBytesToRead - done;
        if (chunk > TUSHI_SYSCALL_MAX_TRANSFER)
            chunk = TUSHI_SYSCALL_MAX_TRANSFER;
        int64_t rc = sys3(TUSHI_SYS_READ, (uint64_t)fd,
                          (uint64_t)(uintptr_t)(p + done), chunk);
        if (rc < 0) {
            *lpNumberOfBytesRead = done;
            map_error(rc);
            return FALSE;
        }
        if (rc == 0)
            break; /* EOF */
        done += (DWORD)rc;
        if (fd == 0)
            break; /* console: return one line/read, don't block */
    }
    *lpNumberOfBytesRead = done;
    return TRUE;
}

WIN32API BOOL WriteConsoleA(HANDLE hConsoleOutput, const void *lpBuffer,
                            DWORD nNumberOfCharsToWrite,
                            LPDWORD lpNumberOfCharsWritten,
                            LPVOID lpReserved)
{
    (void)lpReserved;
    return WriteFile(hConsoleOutput, lpBuffer, nNumberOfCharsToWrite,
                     lpNumberOfCharsWritten, NULL);
}

static BOOL close_thread_handle(HANDLE h);
WIN32API BOOL CloseHandle(HANDLE hObject)
{
    if (close_thread_handle(hObject))
        return TRUE;
    intptr_t v = (intptr_t)hObject;
    if (v == -10 || v == -11 || v == -12)
        return TRUE; /* standard handles are not closable resources */
    if (v >= FILE_HANDLE_BASE && v < FILE_HANDLE_BASE + 1024) {
        int64_t rc = sys3(TUSHI_SYS_CLOSE,
                          (uint64_t)(v - FILE_HANDLE_BASE), 0, 0);
        if (rc < 0) {
            map_error(rc);
            return FALSE;
        }
        return TRUE;
    }
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
}

/* ---- process / time ---- */
WIN32API void ExitProcess(UINT uExitCode)
{
    sys3(TUSHI_SYS_EXIT, uExitCode, 0, 0);
    for (;;) {
        /* EXIT never returns; if it somehow did, do not fall through
         * into whatever follows in .text. */
        __asm__ volatile("hlt");
    }
}

WIN32API DWORD GetTickCount(void)
{
    /* Native ticks run at 100 Hz, Win32 counts milliseconds. */
    int64_t ticks = sys3(TUSHI_SYS_TICKS, 0, 0, 0);
    if (ticks < 0)
        return 0;
    return (DWORD)((uint64_t)ticks * 10u);
}

WIN32API DWORD GetCurrentProcessId(void)
{
    int64_t pid = sys3(TUSHI_SYS_GETPID, 0, 0, 0);
    return pid < 0 ? 0 : (DWORD)pid;
}

/* ---- CreateFileA: path + disposition translation ----
 * "C:\etc\motd", "\etc\motd", "/etc/motd" and relative "etc\motd"
 * all become "/etc/motd" (there is no per-process cwd in M6, so
 * relative paths are root-relative).  Any drive letter is accepted
 * and dropped; UNC paths and ".." components are refused. */
static int translate_path(LPCSTR in, char *out, size_t out_cap)
{
    if (!in || in[0] == '\0') {
        SetLastError(ERROR_INVALID_NAME);
        return -1;
    }
    const char *p = in;
    /* \\?\C:\... extended-length prefix. */
    if (p[0] == '\\' && p[1] == '\\' && p[2] == '?' && p[3] == '\\')
        p += 4;
    else if (p[0] == '\\' && p[1] == '\\') {
        SetLastError(ERROR_BAD_NET_NAME); /* UNC: no network shares */
        return -1;
    }
    if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) &&
        p[1] == ':')
        p += 2;

    size_t o = 0;
    if (o + 1 >= out_cap)
        goto too_long;
    out[o++] = '/';
    int component_start = 1;
    for (size_t i = 0; p[i] != '\0'; i++) {
        char c = p[i];
        if (c == '\\')
            c = '/';
        if ((uint8_t)c < 0x20 || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|') {
            SetLastError(ERROR_INVALID_NAME);
            return -1;
        }
        if (c == '/') {
            if (o > 0 && out[o - 1] == '/') {
                component_start = 1;
                continue; /* collapse duplicate separators */
            }
            component_start = 1;
        } else {
            if (component_start && c == '.' && p[i + 1] == '.' &&
                (p[i + 2] == '\0' || p[i + 2] == '\\' || p[i + 2] == '/')) {
                SetLastError(ERROR_INVALID_NAME);
                return -1;
            }
            component_start = 0;
        }
        if (o + 1 >= out_cap)
            goto too_long;
        out[o++] = c;
    }
    if (o > 1 && out[o - 1] == '/')
        o--; /* trailing separator on a file path */
    out[o] = '\0';
    if (o <= 1) { /* path was just a root/drive */
        SetLastError(ERROR_INVALID_NAME);
        return -1;
    }
    return 0;
too_long:
    SetLastError(ERROR_INVALID_NAME);
    return -1;
}

WIN32API HANDLE CreateFileA(LPCSTR lpFileName, DWORD dwDesiredAccess,
                            DWORD dwShareMode,
                            LPSECURITY_ATTRIBUTES lpSecurityAttributes,
                            DWORD dwCreationDisposition,
                            DWORD dwFlagsAndAttributes,
                            HANDLE hTemplateFile)
{
    (void)dwShareMode; /* sharing modes are not enforced in M6 */
    (void)lpSecurityAttributes;
    (void)dwFlagsAndAttributes;
    (void)hTemplateFile;

    char path[256];
    if (translate_path(lpFileName, path, sizeof(path)) != 0)
        return INVALID_HANDLE_VALUE;

    int want_read = (dwDesiredAccess & GENERIC_READ) != 0;
    int want_write = (dwDesiredAccess & GENERIC_WRITE) != 0;
    if (dwDesiredAccess & GENERIC_ALL)
        want_read = want_write = 1;
    uint64_t flags = 0;
    if (want_read && !want_write)
        flags |= TUSHI_OPEN_READ_ONLY;
    else if (want_write && !want_read)
        flags |= TUSHI_OPEN_WRITE_ONLY;
    else if (!want_read && !want_write)
        flags |= TUSHI_OPEN_READ_ONLY; /* metadata-only open */

    /* Existence pre-check: CREATE_NEW needs it (the native ABI has
     * no O_EXCL; the check-then-create race is documented), and
     * CREATE_ALWAYS/OPEN_ALWAYS report ERROR_ALREADY_EXISTS on
     * success when the file was already there. */
    int existed = 0;
    if (dwCreationDisposition == CREATE_NEW ||
        dwCreationDisposition == CREATE_ALWAYS ||
        dwCreationDisposition == OPEN_ALWAYS) {
        tushi_stat_t st;
        int64_t rc = sys3(TUSHI_SYS_STAT, (uint64_t)(uintptr_t)path,
                          (uint64_t)(uintptr_t)&st, 0);
        existed = rc >= 0;
    }

    switch (dwCreationDisposition) {
    case OPEN_EXISTING:
        break;
    case CREATE_ALWAYS:
        flags |= TUSHI_OPEN_CREATE | TUSHI_OPEN_TRUNC;
        break;
    case OPEN_ALWAYS:
        flags |= TUSHI_OPEN_CREATE;
        break;
    case CREATE_NEW:
        if (existed) {
            SetLastError(ERROR_FILE_EXISTS);
            return INVALID_HANDLE_VALUE;
        }
        flags |= TUSHI_OPEN_CREATE;
        break;
    case TRUNCATE_EXISTING:
        if (!want_write) {
            SetLastError(ERROR_ACCESS_DENIED);
            return INVALID_HANDLE_VALUE;
        }
        flags |= TUSHI_OPEN_TRUNC;
        break;
    default:
        SetLastError(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }

    int64_t fd = sys3(TUSHI_SYS_OPEN, (uint64_t)(uintptr_t)path, flags, 0);
    if (fd < 0) {
        map_error(fd);
        return INVALID_HANDLE_VALUE;
    }
    if (existed && (dwCreationDisposition == CREATE_ALWAYS ||
                    dwCreationDisposition == OPEN_ALWAYS))
        SetLastError(ERROR_ALREADY_EXISTS);
    else
        SetLastError(ERROR_SUCCESS);
    return (HANDLE)(LONG_PTR)(fd + FILE_HANDLE_BASE);
}

/* ---- process heap: free-list allocator inside the 64 KiB arena
 * the loader provides at PEB+0x30.  Block header is 16 bytes
 * (size|used, next-free offset); payloads are 16-byte aligned.
 * Freed blocks are reused (first fit, with splitting) but never
 * coalesced with neighbours. ---- */
#define HEAP_MAGIC 0x5455534849484541ULL /* "TUSHIHEA" */
#define HEAP_HDR_SIZE 32u
#define HEAP_BLOCK_HDR 16u
#define HEAP_MIN_BLOCK 32u

typedef struct {
    uint64_t magic;
    uint64_t top;       /* bump offset from arena base */
    uint64_t free_head; /* offset of first free block, 0 = none */
    uint64_t reserved;
} heap_hdr_t;

static uint8_t *heap_arena(void)
{
    uint64_t peb = gs_read64(TUSHI_TEB_PEB_OFFSET);
    if (peb == 0)
        return NULL;
    uint64_t heap = *(const uint64_t *)(uintptr_t)
        (peb + TUSHI_PEB_PROCESS_HEAP_OFFSET);
    return (uint8_t *)(uintptr_t)heap;
}

static heap_hdr_t *heap_init(uint8_t *arena)
{
    heap_hdr_t *hdr = (heap_hdr_t *)arena;
    if (hdr->magic != HEAP_MAGIC) {
        hdr->magic = HEAP_MAGIC;
        hdr->top = HEAP_HDR_SIZE;
        hdr->free_head = 0;
        hdr->reserved = 0;
    }
    return hdr;
}

WIN32API HANDLE GetProcessHeap(void)
{
    uint8_t *arena = heap_arena();
    if (!arena) {
        SetLastError(ERROR_INVALID_HANDLE);
        return NULL;
    }
    heap_init(arena);
    return (HANDLE)arena;
}

static uint64_t block_size(const uint8_t *arena, uint64_t off)
{
    return *(const uint64_t *)(arena + off) & ~(uint64_t)1;
}

WIN32API LPVOID HeapAlloc(HANDLE hHeap, DWORD dwFlags, SIZE_T dwBytes)
{
    uint8_t *arena = heap_arena();
    if (!arena || hHeap != (HANDLE)arena) {
        SetLastError(ERROR_INVALID_HANDLE);
        return NULL;
    }
    if (dwBytes > TUSHI_WIN_HEAP_SIZE) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    heap_hdr_t *hdr = heap_init(arena);
    uint64_t need = (HEAP_BLOCK_HDR + dwBytes + 15) & ~(uint64_t)15;
    if (need < HEAP_MIN_BLOCK)
        need = HEAP_MIN_BLOCK;

    uint64_t off = 0;
    /* First fit over the free list (bounded walk: a corrupted list
     * must not loop forever). */
    uint64_t prev = 0, cur = hdr->free_head;
    for (int guard = 0; cur != 0 && guard < 4096; guard++) {
        if (cur < HEAP_HDR_SIZE || cur >= TUSHI_WIN_HEAP_SIZE)
            break;
        uint64_t sz = block_size(arena, cur);
        uint64_t next = *(const uint64_t *)(arena + cur + 8);
        if (sz >= need) {
            if (prev == 0)
                hdr->free_head = next;
            else
                *(uint64_t *)(arena + prev + 8) = next;
            off = cur;
            if (sz - need >= HEAP_MIN_BLOCK) {
                /* Split: tail becomes a new free block. */
                uint64_t tail = cur + need;
                *(uint64_t *)(arena + tail) = sz - need;
                *(uint64_t *)(arena + tail + 8) = hdr->free_head;
                hdr->free_head = tail;
            } else {
                need = sz;
            }
            break;
        }
        prev = cur;
        cur = next;
    }
    if (off == 0) {
        if (hdr->top + need > TUSHI_WIN_HEAP_SIZE) {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return NULL;
        }
        off = hdr->top;
        hdr->top += need;
    }
    *(uint64_t *)(arena + off) = need | 1; /* used */
    *(uint64_t *)(arena + off + 8) = 0;
    uint8_t *payload = arena + off + HEAP_BLOCK_HDR;
    if (dwFlags & HEAP_ZERO_MEMORY)
        memset(payload, 0, (size_t)(need - HEAP_BLOCK_HDR));
    return payload;
}

WIN32API BOOL HeapFree(HANDLE hHeap, DWORD dwFlags, LPVOID lpMem)
{
    (void)dwFlags;
    uint8_t *arena = heap_arena();
    if (!arena || hHeap != (HANDLE)arena || !lpMem) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    uint8_t *p = (uint8_t *)lpMem;
    if (p < arena + HEAP_HDR_SIZE + HEAP_BLOCK_HDR ||
        p >= arena + TUSHI_WIN_HEAP_SIZE) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    uint64_t off = (uint64_t)(p - arena) - HEAP_BLOCK_HDR;
    uint64_t raw = *(const uint64_t *)(arena + off);
    if ((raw & 1) == 0 || (raw & ~(uint64_t)1) < HEAP_MIN_BLOCK ||
        off + (raw & ~(uint64_t)1) > TUSHI_WIN_HEAP_SIZE) {
        SetLastError(ERROR_INVALID_PARAMETER); /* double free / corrupt */
        return FALSE;
    }
    heap_hdr_t *hdr = heap_init(arena);
    *(uint64_t *)(arena + off) = raw & ~(uint64_t)1;
    *(uint64_t *)(arena + off + 8) = hdr->free_head;
    hdr->free_head = off;
    return TRUE;
}

/* ---- VirtualAlloc / VirtualFree over native MMAP/MUNMAP.
 * Fixed-address allocation and MEM_DECOMMIT are unsupported;
 * MEM_RESERVE alone commits immediately (documented deviation).
 * PAGE_EXECUTE_READWRITE is refused: the kernel enforces W^X. ---- */
#define VALLOC_TABLE_MAX 32
static struct {
    uint64_t addr;
    uint64_t len;
} g_valloc[VALLOC_TABLE_MAX];

WIN32API LPVOID VirtualAlloc(LPVOID lpAddress, SIZE_T dwSize,
                             DWORD flAllocationType, DWORD flProtect)
{
    if (lpAddress != NULL || dwSize == 0 ||
        !(flAllocationType & (MEM_COMMIT | MEM_RESERVE))) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    uint64_t prot;
    switch (flProtect & ~(DWORD)PAGE_GUARD) {
    case PAGE_NOACCESS: prot = 0; break;
    case PAGE_READONLY: prot = TUSHI_PROT_READ; break;
    case PAGE_READWRITE: prot = TUSHI_PROT_READ | TUSHI_PROT_WRITE; break;
    case PAGE_EXECUTE: prot = TUSHI_PROT_EXEC; break;
    case PAGE_EXECUTE_READ: prot = TUSHI_PROT_READ | TUSHI_PROT_EXEC; break;
    default: /* incl. PAGE_EXECUTE_READWRITE: W^X, refused */
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    if (flProtect & PAGE_GUARD) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    uint64_t len = ((uint64_t)dwSize + 0xfff) & ~(uint64_t)0xfff;
    int slot = -1;
    for (int i = 0; i < VALLOC_TABLE_MAX; i++) {
        if (g_valloc[i].addr == 0) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    int64_t addr = sys3(TUSHI_SYS_MMAP, len, prot, 0);
    if (addr < 0) {
        map_error(addr);
        return NULL;
    }
    g_valloc[slot].addr = (uint64_t)addr;
    g_valloc[slot].len = len;
    return (LPVOID)(uintptr_t)addr;
}

WIN32API BOOL VirtualFree(LPVOID lpAddress, SIZE_T dwSize, DWORD dwFreeType)
{
    if (dwFreeType != MEM_RELEASE || dwSize != 0 || !lpAddress) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    for (int i = 0; i < VALLOC_TABLE_MAX; i++) {
        if (g_valloc[i].addr == (uint64_t)(uintptr_t)lpAddress) {
            int64_t rc = sys3(TUSHI_SYS_MUNMAP, g_valloc[i].addr,
                              g_valloc[i].len, 0);
            if (rc < 0) {
                map_error(rc);
                return FALSE;
            }
            g_valloc[i].addr = 0;
            g_valloc[i].len = 0;
            return TRUE;
        }
    }
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}

/* Absolute self-reference: forces a real DIR64 base relocation into
 * the image (the rest of the code is RIP-relative), so the loader's
 * relocation path is exercised and the DLL stays loadable away from
 * its preferred base. */
BOOL DllEntry(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpReserved);
static void *volatile g_dll_anchor = (void *)DllEntry;

/* DLL entry point: called by the loader stub / LoadLibrary
 * wrapper with DLL_PROCESS_ATTACH and by FreeLibrary with
 * DLL_PROCESS_DETACH (M11 fase 5).  State stays lazily
 * initialised, so it simply returns TRUE. */
BOOL DllEntry(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpReserved)
{
    (void)hinstDLL;
    (void)fdwReason;
    (void)lpReserved;
    (void)g_dll_anchor; /* read so the relocation slot is real */
    return TRUE;
}

/* ---- M11 fase 5: module loader, TLS, threads ---- */

typedef BOOL (*dll_main_fn)(HINSTANCE, DWORD, LPVOID);
typedef void (*tls_callback_fn)(HINSTANCE, DWORD, LPVOID);

static void run_tls_callbacks(uint64_t callbacks_va, uint64_t base,
                              DWORD reason)
{
    if (!callbacks_va)
        return;
    tls_callback_fn *arr = (tls_callback_fn *)(uintptr_t)callbacks_va;
    for (int i = 0; arr[i]; i++)
        arr[i]((HINSTANCE)(uintptr_t)base, reason, NULL);
}

WIN32API HMODULE LoadLibraryA(LPCSTR lpLibFileName)
{
    if (!lpLibFileName) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    tushi_win_module_info_t info;
    int64_t rc = sys3(TUSHI_SYS_WIN_LOAD_LIBRARY,
                      (uint64_t)(uintptr_t)lpLibFileName,
                      (uint64_t)(uintptr_t)&info, 0);
    if (rc < 0) {
        map_error(rc);
        if (rc == -TUSHI_ENOENT)
            SetLastError(ERROR_MOD_NOT_FOUND);
        return NULL;
    }
    if (info.newly_loaded) {
        run_tls_callbacks(info.tls_callbacks, info.base,
                          DLL_PROCESS_ATTACH);
        if (info.entry) {
            dll_main_fn main_fn =
                (dll_main_fn)(uintptr_t)info.entry;
            if (!main_fn((HINSTANCE)(uintptr_t)info.base,
                         DLL_PROCESS_ATTACH, NULL)) {
                tushi_win_module_info_t dummy;
                sys4(TUSHI_SYS_WIN_FREE_LIBRARY, info.base, 1,
                     (uint64_t)(uintptr_t)&dummy, 0);
                SetLastError(ERROR_DLL_INIT_FAILED);
                return NULL;
            }
        }
    }
    return (HMODULE)(uintptr_t)info.base;
}

WIN32API BOOL FreeLibrary(HMODULE hLibModule)
{
    if (!hLibModule) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    tushi_win_module_info_t info;
    int64_t rc = sys4(TUSHI_SYS_WIN_FREE_LIBRARY,
                      (uint64_t)(uintptr_t)hLibModule, 0,
                      (uint64_t)(uintptr_t)&info, 0);
    if (rc < 0) {
        map_error(rc);
        return FALSE;
    }
    if (info.newly_loaded) { /* this free unmaps: detach first */
        run_tls_callbacks(info.tls_callbacks, info.base,
                          DLL_PROCESS_DETACH);
        if (info.entry) {
            dll_main_fn main_fn =
                (dll_main_fn)(uintptr_t)info.entry;
            main_fn((HINSTANCE)(uintptr_t)info.base,
                    DLL_PROCESS_DETACH, NULL);
        }
    }
    rc = sys4(TUSHI_SYS_WIN_FREE_LIBRARY,
              (uint64_t)(uintptr_t)hLibModule, 1,
              (uint64_t)(uintptr_t)&info, 0);
    if (rc < 0) {
        map_error(rc);
        return FALSE;
    }
    return TRUE;
}

WIN32API HMODULE GetModuleHandleA(LPCSTR lpModuleName)
{
    tushi_win_module_info_t info;
    int64_t rc = sys3(TUSHI_SYS_WIN_GET_MODULE,
                      (uint64_t)(uintptr_t)lpModuleName,
                      (uint64_t)(uintptr_t)&info, 0);
    if (rc < 0) {
        map_error(rc);
        if (rc == -TUSHI_ENOENT)
            SetLastError(ERROR_MOD_NOT_FOUND);
        return NULL;
    }
    return (HMODULE)(uintptr_t)rc;
}

WIN32API FARPROC GetProcAddress(HMODULE hModule, LPCSTR lpProcName)
{
    if (!hModule || !lpProcName) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    uint64_t addr = 0;
    int64_t rc = sys4(TUSHI_SYS_WIN_GET_PROC,
                      (uint64_t)(uintptr_t)hModule,
                      (uint64_t)(uintptr_t)lpProcName,
                      (uint64_t)(uintptr_t)&addr, 0);
    if (rc < 0) {
        map_error(rc);
        if (rc == -TUSHI_ENOENT)
            SetLastError(ERROR_PROC_NOT_FOUND);
        return NULL;
    }
    return (FARPROC)(uintptr_t)addr;
}

/* Explicit TLS: slot array at TEB+0x1480 (ThreadLocalStorage-
 * Pointer at TEB+0x58), allocation bitmap at TEB+0x1680 shared
 * with the kernel's implicit-TLS allocator. */
#define TEB_TLS_SLOTS_OFFSET 0x1480u
#define TEB_TLS_BITMAP_OFFSET 0x1680u
static uint64_t *tls_slots(void)
{
    return (uint64_t *)(uintptr_t)(gs_read64(0x30) +
                                   TEB_TLS_SLOTS_OFFSET);
}
static uint64_t *tls_bitmap(void)
{
    return (uint64_t *)(uintptr_t)(gs_read64(0x30) +
                                   TEB_TLS_BITMAP_OFFSET);
}

WIN32API DWORD TlsAlloc(void)
{
    uint64_t *bitmap = tls_bitmap();
    for (int i = 0; i < 64; i++) {
        if (!(*bitmap & (1ULL << i))) {
            *bitmap |= 1ULL << i;
            tls_slots()[i] = 0;
            return (DWORD)i;
        }
    }
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return TLS_OUT_OF_INDEXES;
}

WIN32API BOOL TlsFree(DWORD dwTlsIndex)
{
    if (dwTlsIndex >= 64 ||
        !(*tls_bitmap() & (1ULL << dwTlsIndex))) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *tls_bitmap() &= ~(1ULL << dwTlsIndex);
    tls_slots()[dwTlsIndex] = 0;
    return TRUE;
}

WIN32API LPVOID TlsGetValue(DWORD dwTlsIndex)
{
    if (dwTlsIndex >= 64 ||
        !(*tls_bitmap() & (1ULL << dwTlsIndex))) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    SetLastError(ERROR_SUCCESS);
    return (LPVOID)(uintptr_t)tls_slots()[dwTlsIndex];
}

WIN32API BOOL TlsSetValue(DWORD dwTlsIndex, LPVOID lpTlsValue)
{
    if (dwTlsIndex >= 64 ||
        !(*tls_bitmap() & (1ULL << dwTlsIndex))) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    tls_slots()[dwTlsIndex] = (uint64_t)(uintptr_t)lpTlsValue;
    return TRUE;
}

/* Threads: handle = tid + 0x2000; a small table caches the exit
 * code after WaitForSingleObject reaps the thread. */
#define THREAD_HANDLE_BASE 0x2000
#define MAX_THREAD_HANDLES 16
static struct {
    int tid;
    int done;
    DWORD code;
} g_threads[MAX_THREAD_HANDLES];

/* Entry stack layout from the kernel: [rsp]=0, [rsp+8]=start,
 * [rsp+16]=param (SYSRET cannot deliver RCX). */
__asm__(
    ".globl thread_trampoline\n"
    "thread_trampoline:\n"
    "  mov 8(%rsp), %rax\n"
    "  mov 16(%rsp), %rcx\n"
    "  sub $40, %rsp\n"
    "  call *%rax\n"
    "  mov %eax, %ecx\n"
    "  call ExitThread\n"
    "  hlt\n");
void thread_trampoline(void);

WIN32API HANDLE CreateThread(LPSECURITY_ATTRIBUTES lpThreadAttributes,
                             SIZE_T dwStackSize,
                             LPTHREAD_START_ROUTINE lpStartAddress,
                             LPVOID lpParameter, DWORD dwCreationFlags,
                             LPDWORD lpThreadId)
{
    (void)lpThreadAttributes;
    (void)dwStackSize; /* fixed 64 KiB stack, declared */
    if (!lpStartAddress || dwCreationFlags != 0) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    DWORD tid = 0;
    int64_t rc = sys4(TUSHI_SYS_WIN_CREATE_THREAD,
                      (uint64_t)(uintptr_t)thread_trampoline,
                      (uint64_t)(uintptr_t)lpStartAddress,
                      (uint64_t)(uintptr_t)lpParameter,
                      (uint64_t)(uintptr_t)&tid);
    if (rc < 0) {
        map_error(rc);
        return NULL;
    }
    for (int i = 0; i < MAX_THREAD_HANDLES; i++) {
        if (g_threads[i].tid == 0) {
            g_threads[i].tid = (int)tid;
            g_threads[i].done = 0;
            g_threads[i].code = STILL_ACTIVE;
            break;
        }
    }
    if (lpThreadId)
        *lpThreadId = tid;
    return (HANDLE)(uintptr_t)(tid + THREAD_HANDLE_BASE);
}

WIN32API void ExitThread(DWORD dwExitCode)
{
    sys3(TUSHI_SYS_WIN_EXIT_THREAD, dwExitCode, 0, 0);
    for (;;)
        __asm__ volatile("hlt");
}

WIN32API DWORD GetCurrentThreadId(void)
{
    int64_t tid = sys3(TUSHI_SYS_WIN_GET_TID, 0, 0, 0);
    return tid < 0 ? 0 : (DWORD)tid;
}

static int thread_table_index(HANDLE h)
{
    intptr_t v = (intptr_t)h;
    if (v < THREAD_HANDLE_BASE || v >= THREAD_HANDLE_BASE + 100000)
        return -1;
    int tid = (int)(v - THREAD_HANDLE_BASE);
    for (int i = 0; i < MAX_THREAD_HANDLES; i++)
        if (g_threads[i].tid == tid)
            return i;
    return -1;
}

static BOOL close_thread_handle(HANDLE h)
{
    int i = thread_table_index(h);
    if (i < 0)
        return FALSE;
    g_threads[i].tid = 0;
    g_threads[i].done = 0;
    return TRUE;
}

WIN32API DWORD WaitForSingleObject(HANDLE hHandle, DWORD dwMilliseconds)
{
    int i = thread_table_index(hHandle);
    if (i < 0) {
        SetLastError(ERROR_INVALID_HANDLE);
        return WAIT_FAILED;
    }
    if (g_threads[i].done)
        return WAIT_OBJECT_0;
    uint64_t timeout_ticks = dwMilliseconds == INFINITE
                                 ? UINT64_MAX
                                 : (dwMilliseconds + 9) / 10;
    DWORD code = 0;
    int64_t rc = sys4(TUSHI_SYS_WIN_WAIT_THREAD,
                      (uint64_t)g_threads[i].tid, timeout_ticks,
                      (uint64_t)(uintptr_t)&code, 0);
    if (rc < 0) {
        map_error(rc);
        return WAIT_FAILED;
    }
    if (rc == 0)
        return WAIT_TIMEOUT;
    g_threads[i].done = 1;
    g_threads[i].code = code;
    return WAIT_OBJECT_0;
}

WIN32API BOOL GetExitCodeThread(HANDLE hThread, LPDWORD lpExitCode)
{
    int i = thread_table_index(hThread);
    if (i < 0 || !lpExitCode) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    if (!g_threads[i].done) {
        DWORD code = 0;
        int64_t rc = sys4(TUSHI_SYS_WIN_WAIT_THREAD,
                          (uint64_t)g_threads[i].tid, 0,
                          (uint64_t)(uintptr_t)&code, 0);
        if (rc == 1) {
            g_threads[i].done = 1;
            g_threads[i].code = code;
        }
    }
    *lpExitCode = g_threads[i].done ? g_threads[i].code : STILL_ACTIVE;
    return TRUE;
}

WIN32API void Sleep(DWORD dwMilliseconds)
{
    uint64_t ticks = (dwMilliseconds + 9) / 10;
    if (ticks == 0 && dwMilliseconds > 0)
        ticks = 1;
    sys3(TUSHI_SYS_SLEEP, ticks, 0, 0);
}
