/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Texto UTF-8: decodificar, codificar y comparar nombres sin distinguir mayúsculas. */
#ifndef MONE_UTF8_H
#define MONE_UTF8_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Lee un carácter y avanza *s. */
uint32_t utf8_next(const char **s);

/* Escribe cp en out[*pos], sin pasar de size - 1 (deja sitio para el '\0'). */
void utf8_put(char *out, size_t size, size_t *pos, uint32_t cp);

/* Pasa UTF-16 (con pares sustitutos) a UTF-8 terminado en '\0'. */
void utf16_to_utf8(const uint16_t *in, size_t len, char *out, size_t size);

/* Minúscula simple (ASCII y Latin-1) para comparar nombres de archivo. */
uint32_t unicode_fold(uint32_t c);

/* ¿Es a (terminado en '\0') igual a los blen bytes de b, sin distinguir mayúsculas? */
bool name_equal(const char *a, const char *b, size_t blen);

#endif
