/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Mouse PS/2 (también los USB, que la BIOS o la placa suelen presentar como
 * PS/2). Lleva la posición del puntero dentro de los límites de la pantalla. */
#ifndef MONE_MOUSE_H
#define MONE_MOUSE_H

#include <stdbool.h>
#include <stdint.h>

#define MOUSE_LEFT   0x01
#define MOUSE_RIGHT  0x02
#define MOUSE_MIDDLE 0x04

struct mouse_state {
    int32_t x, y;        /* Posición del puntero, en puntos de la pantalla. */
    uint8_t buttons;     /* MOUSE_LEFT | MOUSE_RIGHT | MOUSE_MIDDLE */
    int32_t wheel;       /* Pasos de la rueda acumulados (hacia abajo, positivo). */
    uint32_t events;     /* Cuenta de paquetes: cambia en cada movimiento. */
};

/* false si no hay mouse PS/2. */
bool mouse_init(void);
bool mouse_present(void);
void mouse_set_bounds(int32_t width, int32_t height);
void mouse_get(struct mouse_state *out);
/* Saca el cambio de botones más viejo que no se leyó (con la posición de
 * ese momento). false si no hay. */
bool mouse_next_click(struct mouse_state *out);
void mouse_clear_clicks(void);
/* Pone el puntero en un lugar (dentro de los límites). */
void mouse_warp(int32_t x, int32_t y);

#endif
