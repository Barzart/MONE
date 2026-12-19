/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* kernel32.dll de MONE (mínima): lo justo para programas de consola
 * sencillos. Más adelante la reemplazará la kernel32 de Wine, que se apoya
 * en ntdll igual que esta. */
#include <stdint.h>

typedef long NTSTATUS;
typedef void *HANDLE;
typedef int BOOL;
typedef uint32_t DWORD;
typedef uint16_t WCHAR;

#define STD_INPUT_HANDLE  ((DWORD)-10)
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define STD_ERROR_HANDLE  ((DWORD)-12)
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)

typedef struct {
    union {
        NTSTATUS Status;
        void *Pointer;
    };
    uintptr_t Information;
} IO_STATUS_BLOCK;

typedef union {
    int64_t QuadPart;
} LARGE_INTEGER;

__declspec(dllimport) NTSTATUS NtWriteFile(HANDLE, HANDLE, void *, void *, IO_STATUS_BLOCK *, const void *,
                                           uint32_t, LARGE_INTEGER *, uint32_t *);
__declspec(dllimport) NTSTATUS NtTerminateProcess(HANDLE, NTSTATUS);
__declspec(dllimport) NTSTATUS NtDelayExecution(uint8_t, const LARGE_INTEGER *);
__declspec(dllimport) uint32_t MoneGetProcessId(void);
__declspec(dllimport) uint64_t MoneUptimeMs(void);
__declspec(dllimport) uint32_t RtlNtStatusToDosError(NTSTATUS);

/* El último error vive en el TEB (bloque de datos del hilo), en gs:[0x68],
 * igual que en Windows: hay programas que lo leen directamente. */
static void set_last_error(DWORD code) {
    __asm__ volatile ("movl %0, %%gs:0x68" : : "r"(code) : "memory");
}

__declspec(dllexport) DWORD GetLastError(void) {
    DWORD code;
    __asm__ volatile ("movl %%gs:0x68, %0" : "=r"(code));
    return code;
}

__declspec(dllexport) void SetLastError(DWORD code) {
    set_last_error(code);
}

__declspec(dllexport) HANDLE GetStdHandle(DWORD which) {
    switch (which) {
    case STD_INPUT_HANDLE:  return (HANDLE)(intptr_t)0x10;
    case STD_OUTPUT_HANDLE: return (HANDLE)(intptr_t)0x14;
    case STD_ERROR_HANDLE:  return (HANDLE)(intptr_t)0x18;
    default:
        set_last_error(6); /* ERROR_INVALID_HANDLE */
        return INVALID_HANDLE_VALUE;
    }
}

__declspec(dllexport) BOOL WriteFile(HANDLE file, const void *buffer, DWORD length, DWORD *written, void *overlapped) {
    (void)overlapped;
    IO_STATUS_BLOCK iosb = { { 0 }, 0 };
    NTSTATUS status = NtWriteFile(file, 0, 0, 0, &iosb, buffer, length, 0, 0);
    if (written != 0) *written = (DWORD)iosb.Information;
    if (status != 0) {
        set_last_error(RtlNtStatusToDosError(status));
        return 0;
    }
    return 1;
}

__declspec(dllexport) BOOL WriteConsoleA(HANDLE console, const void *buffer, DWORD length, DWORD *written, void *reserved) {
    (void)reserved;
    return WriteFile(console, buffer, length, written, 0);
}

/* Texto UTF-16 (el de Windows) a UTF-8 (el de la consola de MONE). */
__declspec(dllexport) BOOL WriteConsoleW(HANDLE console, const WCHAR *buffer, DWORD length, DWORD *written, void *reserved) {
    (void)reserved;
    char out[512];
    DWORD pos = 0, done = 0;
    for (DWORD i = 0; i < length; i++) {
        uint32_t c = buffer[i];
        if (c >= 0xd800 && c < 0xdc00 && i + 1 < length && buffer[i + 1] >= 0xdc00 && buffer[i + 1] < 0xe000) {
            c = 0x10000 + ((c - 0xd800) << 10) + (buffer[i + 1] - 0xdc00u);
            i++;
        }
        if (c < 0x80) {
            out[pos++] = (char)c;
        } else if (c < 0x800) {
            out[pos++] = (char)(0xc0 | (c >> 6));
            out[pos++] = (char)(0x80 | (c & 0x3f));
        } else if (c < 0x10000) {
            out[pos++] = (char)(0xe0 | (c >> 12));
            out[pos++] = (char)(0x80 | ((c >> 6) & 0x3f));
            out[pos++] = (char)(0x80 | (c & 0x3f));
        } else {
            out[pos++] = (char)(0xf0 | (c >> 18));
            out[pos++] = (char)(0x80 | ((c >> 12) & 0x3f));
            out[pos++] = (char)(0x80 | ((c >> 6) & 0x3f));
            out[pos++] = (char)(0x80 | (c & 0x3f));
        }
        done = i + 1;
        if (pos > sizeof(out) - 8 || i + 1 == length) {
            DWORD n;
            if (!WriteFile(console, out, pos, &n, 0)) return 0;
            pos = 0;
        }
    }
    if (written != 0) *written = done;
    return 1;
}

__declspec(dllexport) __attribute__((noreturn)) void ExitProcess(uint32_t code) {
    NtTerminateProcess((HANDLE)(intptr_t)-1, (NTSTATUS)code);
    for (;;) {
    }
}

__declspec(dllexport) void Sleep(DWORD ms) {
    LARGE_INTEGER t = { -(int64_t)ms * 10000 };
    NtDelayExecution(0, &t);
}

__declspec(dllexport) DWORD GetTickCount(void) {
    return (DWORD)MoneUptimeMs();
}

__declspec(dllexport) uint64_t GetTickCount64(void) {
    return MoneUptimeMs();
}

__declspec(dllexport) DWORD GetCurrentProcessId(void) {
    return MoneGetProcessId();
}

__declspec(dllexport) HANDLE GetCurrentProcess(void) {
    return (HANDLE)(intptr_t)-1;
}

__declspec(dllexport) int lstrlenA(const char *s) {
    int n = 0;
    if (s != 0) {
        while (s[n] != '\0') n++;
    }
    return n;
}

int __stdcall DllMainCRTStartup(void *instance, uint32_t reason, void *reserved) {
    (void)instance; (void)reason; (void)reserved;
    return 1;
}
