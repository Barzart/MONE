/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Teclado PS/2 (también lo emulan la mayoría de PCs con teclado USB). */
#ifndef MONE_KEYBOARD_H
#define MONE_KEYBOARD_H

#include <stdint.h>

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

/* Teclas y texto para las ventanas de programas, en orden: un byte de
 * texto (UTF-8, menor que 0x100) o, con KEY_EVENT_KEY, una tecla: su
 * código VK_ (bits 0-7), los modificadores KEY_MOD_* (bits 8-15) y
 * KEY_EVENT_DOWN si se apretó (si no, se soltó). 0 si no hay nada. Solo
 * se guardan mientras el escritorio está abierto. */
#define KEY_EVENT_KEY  0x80000000u
#define KEY_EVENT_DOWN 0x40000000u
#define KEY_MOD_SHIFT  1u
#define KEY_MOD_CTRL   2u
#define KEY_MOD_ALT    4u
#define KEY_MOD_ALTGR  8u
#define KEY_MOD_MONE   16u
uint32_t keyboard_read_event(void);

#endif
