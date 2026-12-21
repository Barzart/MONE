/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Lo que el código del kernel espera del sistema, para probarlo en Linux. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

void *kzalloc(size_t n) { return calloc(1, n); }
void kfree(void *p) { free(p); }
void random_bytes(void *p, size_t n) {
    if (getrandom(p, n, 0) != (ssize_t)n) abort();
}

__attribute__((unused)) static uint8_t *leer_archivo(const char *nombre, size_t *n) {
    FILE *f = fopen(nombre, "rb");
    if (f == NULL) { perror(nombre); exit(2); }
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    rewind(f);
    uint8_t *b = malloc(*n ? *n : 1);
    if (fread(b, 1, *n, f) != *n) exit(2);
    fclose(f);
    return b;
}

__attribute__((unused)) static size_t de_hex(const char *s, uint8_t *o) {
    size_t n = 0;
    while (s[0] && s[1] && s[0] != '\n') {
        if (sscanf(s, "%2hhx", &o[n++]) != 1) exit(2);
        s += 2;
    }
    return n;
}

__attribute__((unused)) static void a_hex(const char *etiqueta, const uint8_t *p, size_t n) {
    printf("%s ", etiqueta);
    for (size_t i = 0; i < n; i++) printf("%02x", p[i]);
    printf("\n");
}
