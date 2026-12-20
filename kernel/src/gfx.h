/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Dibujo en memoria: superficies de puntos de 32 bits (0x00RRGGBB),
 * rectángulos, mezcla con transparencia y texto con una letra de 8x16. */
#ifndef MONE_GFX_H
#define MONE_GFX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct surface {
    uint32_t *px;
    int32_t w, h;
    int32_t pitch;  /* Puntos por fila. */
};

struct rect { int32_t x, y, w, h; };

#define RGB(r, g, b) (((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))

#define FONT_W 8
#define FONT_H 16

bool rect_intersect(struct rect a, struct rect b, struct rect *out);
bool rect_contains(struct rect r, int32_t x, int32_t y);

void gfx_fill(struct surface *s, struct rect r, uint32_t color);
/* Mezcla color sobre lo que hay, con alpha de 0 (nada) a 255 (opaco). */
void gfx_blend(struct surface *s, struct rect r, uint32_t color, uint8_t alpha);
/* Degradado vertical de arriba (top) a abajo (bottom). */
void gfx_gradient(struct surface *s, struct rect r, uint32_t top, uint32_t bottom);
void gfx_frame(struct surface *s, struct rect r, uint32_t color);
/* Copia src (desde sx, sy) a dst en (dx, dy), recortando a clip. */
void gfx_blit(struct surface *dst, int32_t dx, int32_t dy, const struct surface *src,
              int32_t sx, int32_t sy, int32_t w, int32_t h, struct rect clip);
/* Texto UTF-8 en una línea, recortado a clip. Devuelve el ancho en puntos. */
int32_t gfx_text(struct surface *s, int32_t x, int32_t y, const char *utf8, uint32_t color,
                 struct rect clip);
int32_t gfx_text_width(const char *utf8);
/* Esquinas redondeadas: borra (pinta con color) los puntos de afuera. */
/* Rectángulo de esquinas redondas, mezclado con alpha (255 = opaco). */
void gfx_round_blend(struct surface *s, struct rect r, int32_t radius, uint32_t color, uint8_t alpha);
void gfx_round_gradient(struct surface *s, struct rect r, int32_t radius, uint32_t top, uint32_t bottom);
/* Texto agrandado: cada punto de la letra se dibuja como scale x scale (1 a 8). */
int32_t gfx_text_big(struct surface *s, int32_t x, int32_t y, const char *utf8, uint32_t color,
                     struct rect clip, int32_t scale);
void gfx_round_corners(struct surface *s, struct rect r, int32_t radius, uint32_t color);

#endif
