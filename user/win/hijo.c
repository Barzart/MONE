/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Programa hijo para padre.exe: cuenta con qué lo abrieron y sale con el
 * número que le pasaron. Con "espera", se queda dormido para siempre. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

int main(int argc, char **argv) {
    char dir[MAX_PATH], var[32];
    GetCurrentDirectoryA(sizeof(dir), dir);
    if (!GetEnvironmentVariableA("MONE_PRUEBA", var, sizeof(var))) strcpy(var, "(no)");
    printf("Hola, soy el hijo. Argumentos: %d, carpeta: %s, MONE_PRUEBA=%s\n", argc, dir, var);
    fflush(stdout);
    if (argc > 1 && strcmp(argv[1], "espera") == 0) Sleep(INFINITE);
    return argc > 1 ? atoi(argv[1]) : 0;
}
