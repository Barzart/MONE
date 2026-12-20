/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Teclado PS/2 (también lo emulan la mayoría de PCs con teclado USB). */
#ifndef MONE_KEYBOARD_H
#define MONE_KEYBOARD_H

enum keyboard_layout {
    KEYBOARD_LAYOUT_LATAM, /* Español de Latinoamérica (predeterminada). */
    KEYBOARD_LAYOUT_US,    /* Inglés de EE. UU. */
};

void keyboard_init(void);
void keyboard_set_layout(enum keyboard_layout layout);
const char *keyboard_layout_name(void);

/* Devuelve el siguiente byte del texto tecleado (UTF-8), o 0 si no hay ninguno.
 * Letras como ñ o á llegan como dos bytes seguidos. */
char keyboard_read_char(void);
/* Igual, sin mirar qué ventana tiene el teclado (lo usa el escritorio para
 * las ventanas de programas). */
char keyboard_read_raw(void);

#endif
