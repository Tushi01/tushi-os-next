/* Hostile/broken Windows application for Tushi OS NEXT (M6 test):
 * imports NosuchFunction from nosuch.dll, which does not exist.
 * The PE loader must refuse this image with a controlled error
 * (no crash, no partial run); this code must never execute.
 *
 * The import library is generated from a .def file, no DLL needed:
 *   printf 'LIBRARY nosuch.dll\nEXPORTS\n    NosuchFunction\n' \
 *     > nosuch.def
 *   lld -flavor link /lib /def:nosuch.def /machine:x64 \
 *     /out:nosuch.lib
 *   clang -target x86_64-pc-windows-msvc -ffreestanding \
 *     -fno-stack-protector -mno-sse -Wall -Wextra -Werror \
 *     -Icompat/windows -c win_bad.c -o win_bad.obj
 *   lld -flavor link /entry:_start /subsystem:console \
 *     /base:0x140000000 /nodefaultlib win_bad.obj nosuch.lib \
 *     kernel32.lib /out:win_bad.exe
 */
#include "win32.h"

__declspec(dllimport) int NosuchFunction(void);

void _start(void)
{
    /* Unreachable if the loader does its job.  If it ever ran, the
     * marker plus exit code 3 make the failure obvious in the log. */
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD written = 0;
    const char msg[] = "WIN-BAD-RAN\n";
    WriteFile(out, msg, sizeof(msg) - 1, &written, NULL);
    ExitProcess(3 + (NosuchFunction() != 0));
}
