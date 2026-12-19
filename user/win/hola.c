/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Primer programa de Windows para MONE. Se compila con MinGW (el mismo
 * compilador que se usa para hacer programas de Windows) y es un .exe
 * normal: también funciona en Windows. Usa solo kernel32.dll. */
#include <windows.h>

/* En los encabezados de MinGW, RtlZeroMemory es una macro; aquí se usa la
 * función que exporta kernel32 (reenviada a ntdll, como en Windows). */
#undef RtlZeroMemory
__declspec(dllimport) void WINAPI RtlZeroMemory(void *dest, SIZE_T length);

static DWORD length(const char *s) {
    DWORD n = 0;
    while (s[n] != '\0') n++;
    return n;
}

void __cdecl inicio(void) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    const char *msg = "Hola desde un programa de Windows (.exe) en MONE.\r\n";
    DWORD written = 0;
    BOOL ok = WriteFile(out, msg, length(msg), &written, NULL);

    static const WCHAR wide[] = L"Texto UTF-16 con WriteConsoleW: \u00f1and\u00fa, ping\u00fcino.\r\n";
    DWORD wide_written = 0;
    ok = ok && WriteConsoleW(out, wide, sizeof(wide) / sizeof(wide[0]) - 1, &wide_written, NULL);

    char buf[8];
    buf[3] = 'x';
    RtlZeroMemory(buf, sizeof(buf)); /* Función reenviada de kernel32 a ntdll. */
    SetLastError(1234);
    ok = ok && GetLastError() == 1234 && buf[3] == 0;

    ExitProcess(ok && written == length(msg) ? 0 : 1);
}
