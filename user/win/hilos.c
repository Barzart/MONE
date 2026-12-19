/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Varios hilos a la vez: sección crítica, eventos, espera múltiple, hilo
 * suspendido, almacenamiento por hilo (TLS) y código de salida de cada hilo.
 * Al final deja un hilo dormido para siempre: ExitProcess debe terminarlo. */
#include <stdio.h>
#include <windows.h>

#define HILOS 4
#define VUELTAS 20000

static CRITICAL_SECTION seccion;
static volatile LONG contador;
static HANDLE evento;
static DWORD tls;
static __thread int propio; /* Variable con una copia por hilo. */

static DWORD WINAPI sumar(void *arg) {
    int n = (int)(INT_PTR)arg;
    TlsSetValue(tls, (void *)(INT_PTR)(n + 100));
    propio = n;
    for (int i = 0; i < VUELTAS; i++) {
        EnterCriticalSection(&seccion);
        LONG v = contador;
        if ((i & 1023) == 0) Sleep(0); /* Que otro hilo intente entrar a la vez. */
        contador = v + 1;
        LeaveCriticalSection(&seccion);
    }
    if ((INT_PTR)TlsGetValue(tls) != n + 100 || propio != n) return 999;
    return 10 + n;
}

static DWORD WINAPI esperar_evento(void *arg) {
    (void)arg;
    return WaitForSingleObject(evento, 5000) == WAIT_OBJECT_0 ? 7 : 8;
}

static DWORD WINAPI dormir(void *arg) {
    (void)arg;
    Sleep(INFINITE);
    return 0;
}

int main(void) {
    int errores = 0;
    InitializeCriticalSection(&seccion);
    tls = TlsAlloc();
    evento = CreateEventA(NULL, TRUE, FALSE, NULL);

    HANDLE h[HILOS];
    for (int i = 0; i < HILOS; i++) {
        h[i] = CreateThread(NULL, 0, sumar, (void *)(INT_PTR)i, 0, NULL);
        if (h[i] == NULL) {
            printf("No se pudo crear el hilo %d (error %lu)\n", i, GetLastError());
            return 1;
        }
    }
    if (WaitForMultipleObjects(HILOS, h, TRUE, 30000) != WAIT_OBJECT_0) {
        printf("Los hilos no terminaron a tiempo\n");
        return 2;
    }
    for (int i = 0; i < HILOS; i++) {
        DWORD codigo = 0;
        GetExitCodeThread(h[i], &codigo);
        if (codigo != (DWORD)(10 + i)) {
            printf("El hilo %d termino con %lu\n", i, codigo);
            errores++;
        }
        CloseHandle(h[i]);
    }
    printf("Contador: %ld de %d\n", contador, HILOS * VUELTAS);
    if (contador != HILOS * VUELTAS) errores++;

    /* Un hilo creado suspendido no corre hasta ResumeThread. */
    DWORD id;
    HANDLE s = CreateThread(NULL, 0, esperar_evento, NULL, CREATE_SUSPENDED, &id);
    Sleep(50);
    if (WaitForSingleObject(s, 0) != WAIT_TIMEOUT) errores++;
    ResumeThread(s);
    SetEvent(evento);
    DWORD codigo = 0;
    if (WaitForSingleObject(s, 5000) != WAIT_OBJECT_0 || !GetExitCodeThread(s, &codigo) || codigo != 7) {
        printf("El hilo suspendido no funciono (codigo %lu)\n", codigo);
        errores++;
    }
    CloseHandle(s);

    CreateThread(NULL, 0, dormir, NULL, 0, NULL);
    printf(errores == 0 ? "Hilos: todo correcto\n" : "Hilos: %d errores\n", errores);
    return errores;
}
