/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Prueba de las protecciones de MONE (etapa 7b), vista desde un programa
 * de Windows normal:
 *  - direcciones al azar: muestra dónde quedaron el programa, kernel32, la
 *    pila y la memoria dinámica (cambian en cada ejecución),
 *  - /sistema (C:\windows\system32) no se puede cambiar: ni crear un
 *    archivo, ni reemplazar una DLL, ni borrarla, ni renombrarla. */
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

static int fallos;

static void debe_fallar(const char *que, BOOL resultado) {
    DWORD err = GetLastError();
    if (resultado) {
        printf("  MAL: se pudo %s\n", que);
        fallos++;
    } else {
        printf("  Bien: no se pudo %s (error %lu)\n", que, err);
    }
}

int main(void) {
    int local = 0;
    void *dinamica = malloc(32);
    printf("Base del programa: %p\n", (void *)GetModuleHandleA(NULL));
    printf("Base de kernel32: %p\n", (void *)GetModuleHandleA("kernel32.dll"));
    printf("Pila: %p, memoria dinamica: %p\n", (void *)&local, dinamica);
    free(dinamica);

    HANDLE h = CreateFileA("C:\\windows\\system32\\intruso.txt", GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    debe_fallar("crear un archivo en el sistema", h != INVALID_HANDLE_VALUE);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);

    h = CreateFileA("C:\\windows\\system32\\kernel32.dll", GENERIC_WRITE, 0, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    debe_fallar("abrir kernel32.dll para escribir", h != INVALID_HANDLE_VALUE);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);

    debe_fallar("borrar kernel32.dll", DeleteFileA("C:\\windows\\system32\\kernel32.dll"));
    debe_fallar("renombrar kernel32.dll",
                MoveFileA("C:\\windows\\system32\\kernel32.dll", "C:\\kernel32-copia.dll"));
    debe_fallar("crear una carpeta en el sistema", CreateDirectoryA("C:\\windows\\system32\\nueva", NULL));
    debe_fallar("entrar al sistema con ..",
                CopyFileA("C:\\leeme.txt", "C:\\programas\\..\\windows\\system32\\leeme.txt", FALSE));

    /* Leer sí se puede: los programas necesitan las DLL. */
    h = CreateFileA("C:\\windows\\system32\\kernel32.dll", GENERIC_READ, FILE_SHARE_READ, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("  MAL: no se pudo leer kernel32.dll\n");
        fallos++;
    } else {
        CloseHandle(h);
    }
    printf(fallos == 0 ? "Protecciones: OK\n" : "Protecciones: %d fallos\n", fallos);
    return fallos;
}
