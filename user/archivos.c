/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Prueba las llamadas al sistema de archivos: crea una carpeta y un archivo,
 * escribe, agrega, lee, cambia el nombre y borra todo. Devuelve 0 si todo
 * salió bien, o el número del paso que falló. */
#include "lib/mone.h"

static size_t length(const char *s) {
    size_t n = 0;
    while (s[n] != '\0') n++;
    return n;
}

static int fail(int step, int64_t err) {
    mone_print("Fallo en el paso ");
    mone_print_number(step);
    mone_print(" (error ");
    mone_print_number(err);
    mone_print(")\n");
    return step;
}

int main(void) {
    const char *first = "Primera línea escrita por un programa.\n";
    const char *second = "Segunda línea, agregada al final.\n";

    int err = mone_mkdir("/prueba");
    if (err < 0 && err != MONE_ERR_EXISTS) return fail(1, err);

    int fd = mone_open("/prueba/datos.txt", MONE_WRITE | MONE_CREATE | MONE_TRUNCATE);
    if (fd < 0) return fail(2, fd);
    int64_t n = mone_fwrite(fd, first, length(first));
    if (n != (int64_t)length(first)) return fail(3, n);
    mone_close(fd);

    fd = mone_open("/prueba/datos.txt", MONE_WRITE | MONE_APPEND);
    if (fd < 0) return fail(4, fd);
    n = mone_fwrite(fd, second, length(second));
    if (n != (int64_t)length(second)) return fail(5, n);
    mone_close(fd);

    char buf[256];
    fd = mone_open("/prueba/datos.txt", MONE_READ);
    if (fd < 0) return fail(6, fd);
    int64_t size = mone_fsize(fd);
    if (size != (int64_t)(length(first) + length(second))) return fail(7, size);
    n = mone_read(fd, buf, sizeof(buf) - 1);
    if (n != size) return fail(8, n);
    buf[n] = '\0';
    mone_print(buf);
    /* Volver a leer las primeras palabras. */
    mone_seek(fd, 0, 0);
    n = mone_read(fd, buf, 8);
    if (n != 8 || buf[0] != 'P') return fail(9, n);
    mone_close(fd);

    err = mone_rename("/prueba/datos.txt", "/prueba/final.txt");
    if (err < 0) return fail(10, err);
    if (mone_open("/prueba/datos.txt", MONE_READ) != MONE_ERR_NOT_FOUND) return fail(11, 0);
    err = mone_remove("/prueba");
    if (err != MONE_ERR_NOT_EMPTY) return fail(12, err);
    err = mone_remove("/prueba/final.txt");
    if (err < 0) return fail(13, err);
    err = mone_remove("/prueba");
    if (err < 0) return fail(14, err);
    /* Un puntero no válido debe dar error, no romper el kernel. */
    if (mone_open((const char *)0x10, MONE_READ) != MONE_ERR_INVALID) return fail(15, 0);

    mone_print("Prueba de archivos completa.\n");
    return 0;
}
