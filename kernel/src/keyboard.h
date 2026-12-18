/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Teclado PS/2 (también lo emulan la mayoría de PCs con teclado USB). */
#ifndef MONE_KEYBOARD_H
#define MONE_KEYBOARD_H

#include <stdbool.h>

void keyboard_init(void);

/* Devuelve el siguiente carácter tecleado, o 0 si no hay ninguno. */
char keyboard_read_char(void);

#endif
