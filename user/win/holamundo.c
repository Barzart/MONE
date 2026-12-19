/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Un programa de C de Windows como cualquier otro: usa la biblioteca de C
 * (printf, malloc, archivos) de msvcrt.dll y se compila con MinGW. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

int main(int argc, char **argv) {
    printf("Hola, mundo desde printf en MONE.\n");
    printf("Argumentos: %d, programa: %s\n", argc, argv[0]);

    /* Memoria dinámica. */
    char *texto = malloc(64);
    if (texto == NULL) return 1;
    snprintf(texto, 64, "%s %d %.2f", "numeros:", 42, 3.14159);
    printf("%s\n", texto);
    free(texto);

    /* Archivos con la biblioteca de C. */
    FILE *f = fopen("C:\\temp-holamundo.txt", "w");
    if (f == NULL) return 2;
    fprintf(f, "escrito por holamundo.exe\n");
    fclose(f);
    f = fopen("C:\\temp-holamundo.txt", "r");
    if (f == NULL) return 3;
    char linea[64] = "";
    fgets(linea, sizeof(linea), f);
    fclose(f);
    remove("C:\\temp-holamundo.txt");
    printf("Lei del archivo: %s", linea);

    /* Funciones de Windows. */
    SYSTEMTIME st;
    GetLocalTime(&st);
    printf("Ano: %u, Windows %lu.%lu\n", st.wYear, GetVersion() & 0xff, (GetVersion() >> 8) & 0xff);
    return strcmp(linea, "escrito por holamundo.exe\n") == 0 ? 0 : 4;
}
