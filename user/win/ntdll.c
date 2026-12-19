/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* ntdll.dll de MONE (mínima). En Windows, ntdll es la capa más baja: traduce
 * las funciones Nt* a llamadas al kernel. Aquí hace lo mismo con el kernel
 * de MONE. Las demás DLL (kernel32, y más adelante las de Wine) se apoyan en
 * ella. De momento solo hay salida por consola, fin del proceso y esperas. */
#include <stdint.h>
#include "mone-syscall.h"

typedef long NTSTATUS;
typedef void *HANDLE;

#define STATUS_SUCCESS          0x00000000L
#define STATUS_INVALID_HANDLE   ((NTSTATUS)0xC0000008L)

/* Identificadores fijos de la consola (los mismos que devuelve kernel32). */
#define MONE_HANDLE_STDIN  ((HANDLE)(intptr_t)0x10)
#define MONE_HANDLE_STDOUT ((HANDLE)(intptr_t)0x14)
#define MONE_HANDLE_STDERR ((HANDLE)(intptr_t)0x18)

typedef struct {
    union {
        NTSTATUS Status;
        void *Pointer;
    };
    uintptr_t Information;
} IO_STATUS_BLOCK;

typedef union {
    struct {
        uint32_t LowPart;
        int32_t HighPart;
    };
    int64_t QuadPart;
} LARGE_INTEGER;

__declspec(dllexport) NTSTATUS NtWriteFile(HANDLE file, HANDLE event, void *apc, void *apc_context,
                                           IO_STATUS_BLOCK *iosb, const void *buffer, uint32_t length,
                                           LARGE_INTEGER *offset, uint32_t *key) {
    (void)event; (void)apc; (void)apc_context; (void)offset; (void)key;
    if (file != MONE_HANDLE_STDOUT && file != MONE_HANDLE_STDERR) {
        return STATUS_INVALID_HANDLE;
    }
    const char *p = buffer;
    uint32_t done = 0;
    while (done < length) {
        uint32_t chunk = length - done > 4096 ? 4096 : length - done;
        int64_t n = mone_syscall3(MONE_SYS_WRITE, (uint64_t)(p + done), chunk, 0);
        if (n <= 0) break;
        done += (uint32_t)n;
    }
    if (iosb != 0) {
        iosb->Status = STATUS_SUCCESS;
        iosb->Information = done;
    }
    return STATUS_SUCCESS;
}

__declspec(dllexport) NTSTATUS NtTerminateProcess(HANDLE process, NTSTATUS status) {
    (void)process; /* De momento solo el proceso actual. */
    mone_syscall3(MONE_SYS_EXIT, (uint64_t)(uint32_t)status, 0, 0);
    for (;;) {
    }
}

/* interval en unidades de 100 ns; negativo = relativo (lo habitual). */
__declspec(dllexport) NTSTATUS NtDelayExecution(uint8_t alertable, const LARGE_INTEGER *interval) {
    (void)alertable;
    int64_t t = interval->QuadPart;
    uint64_t ms = (uint64_t)(t < 0 ? -t : t) / 10000;
    mone_syscall3(MONE_SYS_SLEEP, ms, 0, 0);
    return STATUS_SUCCESS;
}

__declspec(dllexport) NTSTATUS NtYieldExecution(void) {
    mone_syscall3(MONE_SYS_YIELD, 0, 0, 0);
    return STATUS_SUCCESS;
}

__declspec(dllexport) uint32_t MoneGetProcessId(void) {
    return (uint32_t)mone_syscall3(MONE_SYS_GETPID, 0, 0, 0);
}

__declspec(dllexport) uint64_t MoneUptimeMs(void) {
    return (uint64_t)mone_syscall3(MONE_SYS_UPTIME, 0, 0, 0);
}

__declspec(dllexport) void RtlZeroMemory(void *dest, uintptr_t length) {
    volatile uint8_t *d = dest;
    while (length-- > 0) *d++ = 0;
}

__declspec(dllexport) uint32_t RtlNtStatusToDosError(NTSTATUS status) {
    return status == STATUS_SUCCESS ? 0 : status == STATUS_INVALID_HANDLE ? 6 : 31;
}

/* Punto de entrada de la DLL (el cargador de MONE todavía no lo llama). */
int __stdcall DllMainCRTStartup(void *instance, uint32_t reason, void *reserved) {
    (void)instance; (void)reason; (void)reserved;
    return 1;
}
