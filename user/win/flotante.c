/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Cuentas con coma flotante (registros SSE) mientras otros programas usan
 * el procesador: comprueba que MONE guarda esos registros al cambiar de
 * programa. Se ejecutan dos copias a la vez. */
#include <windows.h>

static void print(const char *s) {
    DWORD n = 0, len = 0;
    while (s[len] != '\0') len++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, len, &n, NULL);
}

void __cdecl inicio(void) {
    volatile double step = 0.5;
    double sum = 0.0;
    for (int round = 0; round < 20; round++) {
        for (int i = 1; i <= 100000; i++) {
            sum += i * step;
        }
        Sleep(5); /* Dejar correr a la otra copia. */
    }
    /* 20 * (0,5 * 100000 * 100001 / 2) = 50000500000, exacto en double. */
    if (sum == 50000500000.0) {
        print("[flotante] resultado correcto\r\n");
        ExitProcess(0);
    }
    print("[flotante] resultado INCORRECTO\r\n");
    ExitProcess(1);
}
