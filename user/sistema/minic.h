/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Las pocas funciones de C que el compilador llama solo (para copiar
 * estructuras o al reconocer un bucle), en las DLL de MONE que no usan
 * biblioteca de C. Se incluye en un solo archivo de cada DLL. */
#ifndef MONE_MINIC_H
#define MONE_MINIC_H

#include <stddef.h>

/* Sin esto, el compilador podría cambiar los bucles por llamadas a estas
 * mismas funciones. */
#define MINIC __attribute__((optimize("no-tree-loop-distribute-patterns")))

MINIC void *memcpy(void *d, const void *s, size_t n) {
    unsigned char *a = d;
    const unsigned char *b = s;
    while (n--) *a++ = *b++;
    return d;
}

MINIC void *memmove(void *d, const void *s, size_t n) {
    unsigned char *a = d;
    const unsigned char *b = s;
    if (a < b) {
        while (n--) *a++ = *b++;
    } else {
        while (n--) a[n] = b[n];
    }
    return d;
}

MINIC void *memset(void *d, int c, size_t n) {
    unsigned char *a = d;
    while (n--) *a++ = (unsigned char)c;
    return d;
}

MINIC size_t strlen(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

MINIC size_t wcslen(const unsigned short *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

#endif
