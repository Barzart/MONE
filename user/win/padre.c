/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Abre otros programas con CreateProcess: espera su código de salida, les
 * pasa argumentos, carpeta y variables de entorno, manda su salida a un
 * archivo, los crea detenidos y los termina. */
#include <stdio.h>
#include <string.h>
#include <windows.h>

static int errores;

static DWORD correr(char *linea, const char *carpeta, DWORD flags, STARTUPINFOA *si, BOOL heredar) {
    STARTUPINFOA vacio = { sizeof(vacio) };
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(NULL, linea, NULL, NULL, heredar, flags, NULL, carpeta, si ? si : &vacio, &pi)) {
        printf("CreateProcess(%s) fallo: %lu\n", linea, GetLastError());
        errores++;
        return 0xffffffff;
    }
    if (flags & CREATE_SUSPENDED) {
        if (WaitForSingleObject(pi.hProcess, 100) != WAIT_TIMEOUT) errores++;
        ResumeThread(pi.hThread);
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD codigo = 0;
    GetExitCodeProcess(pi.hProcess, &codigo);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return codigo;
}

int main(void) {
    SetEnvironmentVariableA("MONE_PRUEBA", "si");

    /* 1. Argumentos, carpeta y entorno; el código de salida vuelve al padre. */
    char l1[] = "hijo.exe 7 uno dos";
    DWORD c = correr(l1, "C:\\documentos", 0, NULL, FALSE);
    printf("El hijo termino con %lu\n", c);
    if (c != 7) errores++;

    /* 2. Programa conocido, con su ruta completa. */
    char l2[] = "C:\\programas\\vuelve.exe";
    if (correr(l2, NULL, 0, NULL, FALSE) != 42) errores++;

    /* 3. Creado detenido: no corre hasta ResumeThread. */
    char l3[] = "hijo.exe 3";
    if (correr(l3, NULL, CREATE_SUSPENDED, NULL, FALSE) != 3) errores++;

    /* 4. La salida del hijo va a un archivo. */
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE f = CreateFileA("C:\\hijo-salida.txt", GENERIC_WRITE, FILE_SHARE_READ, &sa,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    STARTUPINFOA si = { sizeof(si) };
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = f;
    si.hStdError = f;
    char l4[] = "hijo.exe 0 al-archivo";
    correr(l4, NULL, 0, &si, TRUE);
    CloseHandle(f);
    char texto[256] = "";
    FILE *archivo = fopen("C:\\hijo-salida.txt", "r");
    if (archivo == NULL || fgets(texto, sizeof(texto), archivo) == NULL || strstr(texto, "soy el hijo") == NULL) {
        printf("La salida del hijo no llego al archivo\n");
        errores++;
    } else {
        printf("En el archivo: %s", texto);
    }
    if (archivo != NULL) fclose(archivo);
    DeleteFileA("C:\\hijo-salida.txt");

    /* 5. Terminar a un hijo que no termina solo. */
    STARTUPINFOA vacio = { sizeof(vacio) };
    PROCESS_INFORMATION pi;
    char l5[] = "hijo.exe espera";
    if (CreateProcessA(NULL, l5, NULL, NULL, FALSE, 0, NULL, NULL, &vacio, &pi)) {
        Sleep(200);
        TerminateProcess(pi.hProcess, 99);
        DWORD codigo = 0;
        if (WaitForSingleObject(pi.hProcess, 5000) != WAIT_OBJECT_0 || !GetExitCodeProcess(pi.hProcess, &codigo)
            || codigo != 99) {
            printf("No se pudo terminar al hijo (codigo %lu)\n", codigo);
            errores++;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        errores++;
    }

    /* 6. Un programa que no existe. */
    char l6[] = "noexiste.exe";
    STARTUPINFOA v2 = { sizeof(v2) };
    if (CreateProcessA(NULL, l6, NULL, NULL, FALSE, 0, NULL, NULL, &v2, &pi)
        || GetLastError() != ERROR_FILE_NOT_FOUND) {
        printf("noexiste.exe: error %lu\n", GetLastError());
        errores++;
    }

    printf(errores == 0 ? "Procesos: todo correcto\n" : "Procesos: %d errores\n", errores);
    return errores;
}
