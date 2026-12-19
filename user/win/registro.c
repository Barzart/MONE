/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Usa el registro como lo hacen los programas de Windows: crea una clave,
 * guarda valores, los lee, los recorre y los borra. También lee el nombre
 * del sistema. */
#include <stdio.h>
#include <string.h>
#include <windows.h>

int main(void) {
    int errores = 0;
    char texto[128];
    DWORD tam = sizeof(texto), tipo = 0;

    /* El nombre del sistema, como lo ve cualquier programa. */
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "Software\\Microsoft\\Windows NT\\CurrentVersion",
                     "ProductName", RRF_RT_REG_SZ, NULL, texto, &tam) == ERROR_SUCCESS) {
        printf("Sistema: %s\n", texto);
    } else {
        printf("No se pudo leer el nombre del sistema\n");
        errores++;
    }

    HKEY clave;
    DWORD creada;
    LONG r = RegCreateKeyExA(HKEY_CURRENT_USER, "Software\\MONE\\Prueba", 0, NULL, 0,
                             KEY_ALL_ACCESS, NULL, &clave, &creada);
    if (r != ERROR_SUCCESS) {
        printf("RegCreateKeyEx fallo: %ld\n", r);
        return 1;
    }
    const char *saludo = "Hola desde el registro de MONE";
    DWORD numero = 2026;
    RegSetValueExA(clave, "Saludo", 0, REG_SZ, (const BYTE *)saludo, (DWORD)strlen(saludo) + 1);
    RegSetValueExA(clave, "Anio", 0, REG_DWORD, (const BYTE *)&numero, sizeof(numero));
    HKEY hija;
    RegCreateKeyExA(clave, "Hija", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &hija, NULL);
    RegCloseKey(hija);

    tam = sizeof(texto);
    if (RegQueryValueExA(clave, "saludo", NULL, &tipo, (BYTE *)texto, &tam) != ERROR_SUCCESS
        || tipo != REG_SZ || strcmp(texto, saludo) != 0) {
        printf("No se leyo bien el saludo\n");
        errores++;
    } else {
        printf("Leido: %s\n", texto);
    }
    DWORD leido = 0;
    tam = sizeof(leido);
    if (RegQueryValueExA(clave, "Anio", NULL, &tipo, (BYTE *)&leido, &tam) != ERROR_SUCCESS || leido != 2026) {
        printf("No se leyo bien el numero\n");
        errores++;
    }

    DWORD subclaves = 0, valores = 0;
    RegQueryInfoKeyA(clave, NULL, NULL, NULL, &subclaves, NULL, NULL, &valores, NULL, NULL, NULL, NULL);
    printf("Subclaves: %lu, valores: %lu\n", subclaves, valores);
    if (subclaves != 1 || valores != 2) errores++;

    char nombre[64];
    DWORD largo = sizeof(nombre);
    if (RegEnumValueA(clave, 1, nombre, &largo, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) errores++;
    largo = sizeof(nombre);
    if (RegEnumKeyExA(clave, 0, nombre, &largo, NULL, NULL, NULL, NULL) != ERROR_SUCCESS
        || strcmp(nombre, "Hija") != 0) {
        errores++;
    }
    if (RegEnumKeyExA(clave, 1, nombre, &largo, NULL, NULL, NULL, NULL) != ERROR_NO_MORE_ITEMS) errores++;

    RegDeleteValueA(clave, "Saludo");
    tam = sizeof(texto);
    if (RegQueryValueExA(clave, "Saludo", NULL, NULL, (BYTE *)texto, &tam) != ERROR_FILE_NOT_FOUND) errores++;
    if (RegDeleteKeyA(clave, "Hija") != ERROR_SUCCESS) errores++;
    RegCloseKey(clave);
    if (RegDeleteKeyA(HKEY_CURRENT_USER, "Software\\MONE\\Prueba") != ERROR_SUCCESS) errores++;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\MONE\\Prueba", 0, KEY_READ, &clave) != ERROR_FILE_NOT_FOUND) {
        errores++;
    }

    printf(errores == 0 ? "Registro: todo correcto\n" : "Registro: %d errores\n", errores);
    return errores;
}
