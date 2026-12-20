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

/* Unicode a la página de códigos 437 de la letra: lo que usa el español. */
static uint8_t to_cp437(uint32_t cp) {
    if (cp < 0x80) return (uint8_t)cp;
    static const struct { uint16_t u; uint8_t c; } table[] = {
        { 0xe1, 0xa0 }, { 0xe9, 0x82 }, { 0xed, 0xa1 }, { 0xf3, 0xa2 }, { 0xfa, 0xa3 },
        { 0xf1, 0xa4 }, { 0xd1, 0xa5 }, { 0xfc, 0x81 }, { 0xdc, 0x9a }, { 0xc9, 0x90 },
        { 0xbf, 0xa8 }, { 0xa1, 0xad }, { 0xc1, 'A' }, { 0xcd, 'I' }, { 0xd3, 'O' },
        { 0xda, 'U' }, { 0xb0, 0xf8 }, { 0xe7, 0x87 }, { 0xc7, 0x80 }, { 0xe0, 0x85 },
        { 0xe8, 0x8a }, { 0xe2, 0x83 }, { 0xea, 0x88 }, { 0xf4, 0x93 }, { 0xe4, 0x84 },
        { 0xf6, 0x94 }, { 0xb7, 0xfa }, { 0x2022, 0x07 }, { 0xab, 0xae }, { 0xbb, 0xaf },
    };
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
        if (table[i].u == cp) return table[i].c;
    }
    return '?';
}

int32_t gfx_text_width(const char *utf8) {
    int32_t n = 0;
    while (*utf8 != '\0') {
        utf8_next(&utf8);
        n++;
    }
    return n * FONT_W;
}

int32_t gfx_text(struct surface *s, int32_t x, int32_t y, const char *utf8, uint32_t color,
                 struct rect clip) {
    struct rect c;
    if (!clip_to(s, clip, &c)) return 0;
    int32_t start = x;
    while (*utf8 != '\0') {
        uint8_t ch = to_cp437(utf8_next(&utf8));
        const uint8_t *glyph = gfx_font8x16 + ch * 16;
        for (int32_t gy = 0; gy < FONT_H; gy++) {
            int32_t py = y + gy;
            if (py < c.y || py >= c.y + c.h) continue;
            uint8_t bits = glyph[gy];
            uint32_t *row = s->px + (size_t)py * (size_t)s->pitch;
            for (int32_t gx = 0; gx < FONT_W; gx++) {
                int32_t px = x + gx;
                if ((bits & (0x80 >> gx)) && px >= c.x && px < c.x + c.w) row[px] = color;
            }
        }
        x += FONT_W;
    }
    return x - start;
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

int32_t gfx_text_big(struct surface *s, int32_t x, int32_t y, const char *utf8, uint32_t color,
                     struct rect clip, int32_t scale) {
    if (scale < 1) scale = 1;
    if (scale > 8) scale = 8;
    int32_t start = x;
    while (*utf8 != '\0') {
        uint8_t ch = to_cp437(utf8_next(&utf8));
        const uint8_t *glyph = gfx_font8x16 + ch * 16;
        for (int32_t gy = 0; gy < FONT_H; gy++) {
            for (int32_t gx = 0; gx < FONT_W; gx++) {
                if (!(glyph[gy] & (0x80 >> gx))) continue;
                struct rect dot = { x + gx * scale, y + gy * scale, scale, scale }, d;
                if (rect_intersect(dot, clip, &d)) gfx_fill(s, d, color);
            }
        }
        x += FONT_W * scale;
    }
    return x - start;
}
