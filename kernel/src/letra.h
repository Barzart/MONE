/* SPDX-License-Identifier: GPL-2.0-or-later */
/* MONE Letra ya dibujada (con bordes suaves) en un tamaño: la usan el
 * escritorio del kernel y gdi32.dll. Los datos los hace
 * scripts/hacer-letra.py al compilar. */
#ifndef MONE_LETRA_H
#define MONE_LETRA_H

#include <stdint.h>

struct letra_glifo {
    uint32_t cp;        /* Letra (Unicode). */
    int8_t x, y;        /* Esquina del dibujo respecto al punto de la línea base. */
    uint8_t w, h;       /* Tamaño del dibujo. */
    uint8_t avance;     /* Cuánto se mueve el cursor. */
    uint32_t datos;     /* Dónde empieza en alfa[] (w * h valores de 0 a 255). */
};

struct letra {
    uint8_t px;         /* Tamaño de la letra (em) en puntos. */
    uint8_t ascenso;    /* De arriba de la línea a la línea base. */
    uint8_t alto;       /* Alto de una línea. */
    uint8_t negrita;
    uint16_t n;         /* Glifos, ordenados por cp. */
    const struct letra_glifo *glifos;
    const uint8_t *alfa;
};

/* Busca la letra cp; NULL si MONE Letra no la tiene (entonces se usa la
 * letra de 8x16). */
static inline const struct letra_glifo *letra_glifo(const struct letra *l, uint32_t cp) {
    int lo = 0, hi = (int)l->n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (l->glifos[mid].cp == cp) return &l->glifos[mid];
        if (l->glifos[mid].cp < cp) lo = mid + 1;
        else hi = mid - 1;
    }
    return 0;
}

/* Las letras que hace hacer-letra.py. */
extern const struct letra letra_r12, letra_r14, letra_r18, letra_r24;
extern const struct letra letra_b12, letra_b14, letra_b18, letra_b24, letra_b28;

#endif
