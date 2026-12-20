/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "gfx.h"
#include "utf8.h"

extern const uint8_t gfx_font8x16[256 * 16];

static int32_t min32(int32_t a, int32_t b) { return a < b ? a : b; }
static int32_t max32(int32_t a, int32_t b) { return a > b ? a : b; }

bool rect_intersect(struct rect a, struct rect b, struct rect *out) {
    int32_t x0 = max32(a.x, b.x), y0 = max32(a.y, b.y);
    int32_t x1 = min32(a.x + a.w, b.x + b.w), y1 = min32(a.y + a.h, b.y + b.h);
    if (x1 <= x0 || y1 <= y0) return false;
    *out = (struct rect){ x0, y0, x1 - x0, y1 - y0 };
    return true;
}

bool rect_contains(struct rect r, int32_t x, int32_t y) {
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

static bool clip_to(struct surface *s, struct rect r, struct rect *out) {
    return rect_intersect(r, (struct rect){ 0, 0, s->w, s->h }, out);
}

void gfx_fill(struct surface *s, struct rect r, uint32_t color) {
    struct rect c;
    if (!clip_to(s, r, &c)) return;
    for (int32_t y = c.y; y < c.y + c.h; y++) {
        uint32_t *row = s->px + (size_t)y * (size_t)s->pitch;
        for (int32_t x = c.x; x < c.x + c.w; x++) row[x] = color;
    }
}

static uint32_t mix(uint32_t under, uint32_t over, uint32_t a) {
    uint32_t r = (((over >> 16) & 0xff) * a + ((under >> 16) & 0xff) * (255 - a)) / 255;
    uint32_t g = (((over >> 8) & 0xff) * a + ((under >> 8) & 0xff) * (255 - a)) / 255;
    uint32_t b = ((over & 0xff) * a + (under & 0xff) * (255 - a)) / 255;
    return (r << 16) | (g << 8) | b;
}

void gfx_blend(struct surface *s, struct rect r, uint32_t color, uint8_t alpha) {
    struct rect c;
    if (!clip_to(s, r, &c)) return;
    for (int32_t y = c.y; y < c.y + c.h; y++) {
        uint32_t *row = s->px + (size_t)y * (size_t)s->pitch;
        for (int32_t x = c.x; x < c.x + c.w; x++) row[x] = mix(row[x], color, alpha);
    }
}

void gfx_gradient(struct surface *s, struct rect r, uint32_t top, uint32_t bottom) {
    struct rect c;
    if (r.h <= 0 || !clip_to(s, r, &c)) return;
    for (int32_t y = c.y; y < c.y + c.h; y++) {
        uint32_t a = (uint32_t)((y - r.y) * 255 / (r.h > 1 ? r.h - 1 : 1));
        uint32_t color = mix(top, bottom, a);
        uint32_t *row = s->px + (size_t)y * (size_t)s->pitch;
        for (int32_t x = c.x; x < c.x + c.w; x++) row[x] = color;
    }
}

void gfx_frame(struct surface *s, struct rect r, uint32_t color) {
    gfx_fill(s, (struct rect){ r.x, r.y, r.w, 1 }, color);
    gfx_fill(s, (struct rect){ r.x, r.y + r.h - 1, r.w, 1 }, color);
    gfx_fill(s, (struct rect){ r.x, r.y, 1, r.h }, color);
    gfx_fill(s, (struct rect){ r.x + r.w - 1, r.y, 1, r.h }, color);
}

void gfx_blit(struct surface *dst, int32_t dx, int32_t dy, const struct surface *src,
              int32_t sx, int32_t sy, int32_t w, int32_t h, struct rect clip) {
    /* Recortar la parte de src que existe. */
    if (sx < 0) { dx -= sx; w += sx; sx = 0; }
    if (sy < 0) { dy -= sy; h += sy; sy = 0; }
    w = min32(w, src->w - sx);
    h = min32(h, src->h - sy);
    struct rect c;
    if (w <= 0 || h <= 0 || !clip_to(dst, (struct rect){ dx, dy, w, h }, &c)) return;
    if (!rect_intersect(c, clip, &c)) return;
    for (int32_t y = c.y; y < c.y + c.h; y++) {
        const uint32_t *from = src->px + (size_t)(sy + y - dy) * (size_t)src->pitch + (sx + c.x - dx);
        uint32_t *to = dst->px + (size_t)y * (size_t)dst->pitch + c.x;
        for (int32_t x = 0; x < c.w; x++) to[x] = from[x];
    }
}

#include "cp437.h"
#include "letra.h"

/* Dibuja (o solo mide, si s es NULL) texto con MONE Letra. y es la parte
 * de arriba de la línea. Las letras que MONE Letra no tiene salen con la
 * letra de 8x16 (al doble en los tamaños grandes). */
static int32_t text_with(struct surface *s, int32_t x, int32_t y, const char *utf8, uint32_t color,
                         struct rect clip, const struct letra *l) {
    struct rect c = { 0, 0, 0, 0 };
    if (s != NULL && !clip_to(s, clip, &c)) s = NULL;
    int32_t start = x, base = y + l->ascenso;
    while (*utf8 != '\0') {
        uint32_t cp = utf8_next(&utf8);
        const struct letra_glifo *g = letra_glifo(l, cp);
        if (g != NULL) {
            if (s != NULL) {
                const uint8_t *a = l->alfa + g->datos;
                for (int32_t gy = 0; gy < g->h; gy++) {
                    int32_t py = base + g->y + gy;
                    if (py < c.y || py >= c.y + c.h) continue;
                    uint32_t *row = s->px + (size_t)py * (size_t)s->pitch;
                    for (int32_t gx = 0; gx < g->w; gx++) {
                        int32_t px = x + g->x + gx;
                        uint32_t v = a[gy * g->w + gx];
                        if (v == 0 || px < c.x || px >= c.x + c.w) continue;
                        row[px] = v == 255 ? color : mix(row[px], color, v);
                    }
                }
            }
            x += g->avance;
            continue;
        }
        int32_t scale = l->px >= 24 ? 2 : 1;
        if (s != NULL) {
            const uint8_t *glyph = gfx_font8x16 + to_cp437(cp) * 16;
            int32_t top = y + (l->alto - FONT_H * scale) / 2;
            for (int32_t gy = 0; gy < FONT_H * scale; gy++) {
                int32_t py = top + gy;
                if (py < c.y || py >= c.y + c.h) continue;
                uint32_t *row = s->px + (size_t)py * (size_t)s->pitch;
                for (int32_t gx = 0; gx < FONT_W * scale; gx++) {
                    int32_t px = x + gx;
                    if ((glyph[gy / scale] & (0x80 >> (gx / scale))) && px >= c.x && px < c.x + c.w) row[px] = color;
                }
            }
        }
        x += FONT_W * scale;
    }
    return x - start;
}

int32_t gfx_text_font(struct surface *s, int32_t x, int32_t y, const char *utf8, uint32_t color,
                      struct rect clip, enum gfx_font font) {
    const struct letra *l = font == GFX_BOLD ? &letra_b14 : font == GFX_BIG ? &letra_b28 : &letra_r14;
    return text_with(s, x, y, utf8, color, clip, l);
}

int32_t gfx_text_font_width(const char *utf8, enum gfx_font font) {
    return gfx_text_font(NULL, 0, 0, utf8, 0, (struct rect){ 0, 0, 0, 0 }, font);
}

int32_t gfx_text_width(const char *utf8) { return gfx_text_font_width(utf8, GFX_REGULAR); }

int32_t gfx_text(struct surface *s, int32_t x, int32_t y, const char *utf8, uint32_t color,
                 struct rect clip) {
    return gfx_text_font(s, x, y, utf8, color, clip, GFX_REGULAR);
}

void gfx_round_corners(struct surface *s, struct rect r, int32_t radius, uint32_t color) {
    for (int32_t i = 0; i < radius; i++) {
        for (int32_t j = 0; j < radius; j++) {
            int32_t dx = radius - i, dy = radius - j;
            if (dx * dx + dy * dy <= radius * radius) continue;
            struct rect pts[4] = {
                { r.x + i, r.y + j, 1, 1 }, { r.x + r.w - 1 - i, r.y + j, 1, 1 },
                { r.x + i, r.y + r.h - 1 - j, 1, 1 }, { r.x + r.w - 1 - i, r.y + r.h - 1 - j, 1, 1 },
            };
            for (int k = 0; k < 4; k++) gfx_fill(s, pts[k], color);
        }
    }
}

/* Cuántos puntos se mete la fila j (contada desde el borde) en una esquina
 * redonda de ese radio. */
static int32_t corner_inset(int32_t j, int32_t radius) {
    if (j >= radius) return 0;
    int32_t dy = radius - j;
    int32_t i = 0;
    while (i < radius && (radius - i) * (radius - i) + dy * dy > radius * radius + radius) i++;
    return i;
}

static int32_t round_inset(struct rect r, int32_t y, int32_t radius) {
    int32_t j = y - r.y, k = r.y + r.h - 1 - y;
    return corner_inset(j < k ? j : k, radius);
}

void gfx_round_blend(struct surface *s, struct rect r, int32_t radius, uint32_t color, uint8_t alpha) {
    struct rect c;
    if (!clip_to(s, r, &c)) return;
    if (radius * 2 > r.w) radius = r.w / 2;
    if (radius * 2 > r.h) radius = r.h / 2;
    for (int32_t y = c.y; y < c.y + c.h; y++) {
        int32_t in = round_inset(r, y, radius);
        int32_t x0 = r.x + in > c.x ? r.x + in : c.x;
        int32_t x1 = r.x + r.w - in < c.x + c.w ? r.x + r.w - in : c.x + c.w;
        uint32_t *row = s->px + (size_t)y * (size_t)s->pitch;
        for (int32_t x = x0; x < x1; x++) row[x] = alpha == 255 ? color : mix(row[x], color, alpha);
    }
}

void gfx_round_gradient(struct surface *s, struct rect r, int32_t radius, uint32_t top, uint32_t bottom) {
    struct rect c;
    if (r.h <= 0 || !clip_to(s, r, &c)) return;
    if (radius * 2 > r.w) radius = r.w / 2;
    if (radius * 2 > r.h) radius = r.h / 2;
    for (int32_t y = c.y; y < c.y + c.h; y++) {
        uint32_t color = mix(top, bottom, (uint32_t)((y - r.y) * 255 / (r.h > 1 ? r.h - 1 : 1)));
        int32_t in = round_inset(r, y, radius);
        int32_t x0 = r.x + in > c.x ? r.x + in : c.x;
        int32_t x1 = r.x + r.w - in < c.x + c.w ? r.x + r.w - in : c.x + c.w;
        uint32_t *row = s->px + (size_t)y * (size_t)s->pitch;
        for (int32_t x = x0; x < x1; x++) row[x] = color;
    }
}
