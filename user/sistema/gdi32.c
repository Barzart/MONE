/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* gdi32.dll mínima de MONE: dibujo en la memoria de una ventana con
 * pinceles, plumas y la letra de 8x16 puntos. La user32.dll de MONE crea los
 * "DC" (contextos de dibujo) de cada ventana con MoneCreateDC. */
#define WINGDIAPI
#define _GDI32_
#include <windows.h>
#include "cp437.h"
#include "gdi_mone.h"
#include "letra.h"

extern const uint8_t gfx_font8x16[256 * 16];

#define FONT_W 8
#define FONT_H 16
#define MAGIC 0x4d4f4e45u /* "MONE" */

enum { T_BRUSH = OBJ_BRUSH, T_PEN = OBJ_PEN, T_FONT = OBJ_FONT, T_DC = OBJ_DC, T_MEMDC = OBJ_MEMDC,
       T_BITMAP = OBJ_BITMAP };

#define MAX_BITMAP_SIDE 16384
#define MAX_BITMAP_PIXELS (64u * 1024 * 1024)

struct gdiobj {
    DWORD magic;
    int type;
    BOOL stock;
    COLORREF color;
    BOOL null;   /* Pincel o pluma que no dibuja. */
    int width;   /* Plumas. */
    const struct letra *letra; /* Letras: MONE Letra, o NULL para la de 8x16 (ancho fijo). */
};

/* Imagen en memoria: puntos de 32 bits; stride en bytes (negativo si las
 * filas están de abajo hacia arriba, como en las DIB de Windows). */
struct bitmap {
    struct gdiobj obj;
    int w, h;
    DWORD *top;          /* Primera fila de arriba. */
    ptrdiff_t stride;
    void *mem;           /* Lo que hay que liberar (NULL si no es nuestro). */
    BOOL section;        /* CreateDIBSection: el programa escribe los puntos. */
    struct dc *selected; /* El DC de memoria que la tiene elegida. */
};

struct dc {
    struct gdiobj obj;
    DWORD *bits;         /* Primera fila de arriba. */
    int w, h;
    ptrdiff_t stride;    /* En bytes. */
    struct bitmap *bitmap; /* DC de memoria: la imagen elegida. */
    int ox, oy;  /* El punto (0, 0) del DC dentro de la imagen. */
    RECT clip;   /* En puntos de la imagen. */
    COLORREF text, bk;
    int bkmode;
    UINT align;  /* SetTextAlign. */
    struct gdiobj *brush, *pen, *font;
    POINT pos;
};

static struct gdiobj stock[STOCK_LAST + 1];

#define OBJ_SIZE (sizeof(struct dc) > sizeof(struct bitmap) ? sizeof(struct dc) : sizeof(struct bitmap))

static DWORD *row(struct dc *d, int y) { return (DWORD *)((char *)d->bits + (ptrdiff_t)y * d->stride); }

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        static const struct { int i, type; COLORREF c; BOOL null; } init[] = {
            { WHITE_BRUSH, T_BRUSH, RGB(255, 255, 255), FALSE }, { LTGRAY_BRUSH, T_BRUSH, RGB(192, 192, 192), FALSE },
            { GRAY_BRUSH, T_BRUSH, RGB(128, 128, 128), FALSE }, { DKGRAY_BRUSH, T_BRUSH, RGB(64, 64, 64), FALSE },
            { BLACK_BRUSH, T_BRUSH, RGB(0, 0, 0), FALSE }, { NULL_BRUSH, T_BRUSH, 0, TRUE },
            { WHITE_PEN, T_PEN, RGB(255, 255, 255), FALSE }, { BLACK_PEN, T_PEN, RGB(0, 0, 0), FALSE },
            { NULL_PEN, T_PEN, 0, TRUE }, { OEM_FIXED_FONT, T_FONT, 0, FALSE }, { ANSI_FIXED_FONT, T_FONT, 0, FALSE },
            { ANSI_VAR_FONT, T_FONT, 0, FALSE }, { SYSTEM_FONT, T_FONT, 0, FALSE }, { DEVICE_DEFAULT_FONT, T_FONT, 0, FALSE },
            { SYSTEM_FIXED_FONT, T_FONT, 0, FALSE }, { DEFAULT_GUI_FONT, T_FONT, 0, FALSE }, { DC_BRUSH, T_BRUSH, RGB(255, 255, 255), FALSE },
            { DC_PEN, T_PEN, RGB(0, 0, 0), FALSE },
        };
        for (size_t k = 0; k < sizeof(init) / sizeof(init[0]); k++) {
            struct gdiobj *o = &stock[init[k].i];
            o->magic = MAGIC;
            o->type = init[k].type;
            o->stock = TRUE;
            o->color = init[k].c;
            o->null = init[k].null;
            o->width = 1;
        }
        /* Las letras del sistema son MONE Letra; las de ancho fijo, la de 8x16. */
        stock[SYSTEM_FONT].letra = &letra_r14;
        stock[DEFAULT_GUI_FONT].letra = &letra_r14;
        stock[ANSI_VAR_FONT].letra = &letra_r14;
        stock[DEVICE_DEFAULT_FONT].letra = &letra_r14;
    }
    return TRUE;
}

static struct gdiobj *obj(HGDIOBJ h, int type) {
    struct gdiobj *o = (struct gdiobj *)h;
    if (o == NULL) return NULL;
    /* Un handle que no es nuestro no se toca (puede ser cualquier número). */
    if (o >= stock && o <= &stock[STOCK_LAST]) return o->magic == MAGIC && (type == 0 || o->type == type) ? o : NULL;
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(o, &mbi, sizeof(mbi)) == 0 || mbi.State != MEM_COMMIT
        || !(mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE))) return NULL;
    if ((char *)o + OBJ_SIZE > (char *)mbi.BaseAddress + mbi.RegionSize) return NULL;
    if (o->magic != MAGIC || (type != 0 && o->type != type)) return NULL;
    return o;
}

static struct dc *getdc(HDC h) {
    struct gdiobj *o = obj(h, 0);
    return o != NULL && (o->type == T_DC || o->type == T_MEMDC) ? (struct dc *)o : NULL;
}

static BOOL intersect(RECT *out, const RECT *a, const RECT *b) {
    out->left = a->left > b->left ? a->left : b->left;
    out->top = a->top > b->top ? a->top : b->top;
    out->right = a->right < b->right ? a->right : b->right;
    out->bottom = a->bottom < b->bottom ? a->bottom : b->bottom;
    if (out->left >= out->right || out->top >= out->bottom) {
        *out = (RECT){ 0, 0, 0, 0 };
        return FALSE;
    }
    return TRUE;
}

static void *alloc(size_t n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n); }

static DWORD px(COLORREF c) { return ((DWORD)GetRValue(c) << 16) | ((DWORD)GetGValue(c) << 8) | GetBValue(c); }

/* ---- Para user32 ---- */

HDC WINAPI MoneCreateDC(DWORD *bits, int w, int h, int pitch, int ox, int oy, const RECT *clip) {
    struct dc *d = alloc(OBJ_SIZE);
    if (d == NULL) return NULL;
    d->obj.magic = MAGIC;
    d->obj.type = T_DC;
    d->bits = bits;
    d->w = w;
    d->h = h;
    d->stride = (ptrdiff_t)pitch * 4;
    d->ox = ox;
    d->oy = oy;
    RECT all = { 0, 0, w, h };
    if (clip == NULL) d->clip = all;
    else intersect(&d->clip, clip, &all);
    d->text = RGB(0, 0, 0);
    d->bk = RGB(255, 255, 255);
    d->bkmode = OPAQUE;
    d->brush = &stock[WHITE_BRUSH];
    d->pen = &stock[BLACK_PEN];
    d->font = &stock[SYSTEM_FONT];
    return (HDC)d;
}

BOOL WINAPI MoneDeleteDC(HDC h) {
    struct dc *d = getdc(h);
    if (d == NULL) return FALSE;
    if (d->bitmap != NULL) d->bitmap->selected = NULL;
    d->obj.magic = 0;
    return HeapFree(GetProcessHeap(), 0, d);
}

/* Rellena en coordenadas del DC, recortando. */
static void fill(struct dc *d, int l, int t, int r, int b, DWORD color) {
    RECT rc = { l + d->ox, t + d->oy, r + d->ox, b + d->oy }, c;
    if (!intersect(&c, &rc, &d->clip)) return;
    for (int y = c.top; y < c.bottom; y++) {
        DWORD *r = row(d, y);
        for (int x = c.left; x < c.right; x++) r[x] = color;
    }
}

/* Mezcla color sobre el punto con alpha de 0 a 255 (bordes suaves de la letra). */
static void blend_dot(struct dc *d, int x, int y, DWORD color, unsigned a) {
    x += d->ox;
    y += d->oy;
    if (x < d->clip.left || x >= d->clip.right || y < d->clip.top || y >= d->clip.bottom) return;
    DWORD *p = &row(d, y)[x];
    if (a >= 255) { *p = color; return; }
    DWORD u = *p;
    DWORD r = (((color >> 16) & 0xff) * a + ((u >> 16) & 0xff) * (255 - a)) / 255;
    DWORD g = (((color >> 8) & 0xff) * a + ((u >> 8) & 0xff) * (255 - a)) / 255;
    DWORD b = ((color & 0xff) * a + (u & 0xff) * (255 - a)) / 255;
    *p = (r << 16) | (g << 8) | b;
}

static void dot(struct dc *d, int x, int y, DWORD color) {
    x += d->ox;
    y += d->oy;
    if (x >= d->clip.left && x < d->clip.right && y >= d->clip.top && y < d->clip.bottom) {
        row(d, y)[x] = color;
    }
}

int WINAPI MoneFillRect(HDC h, const RECT *r, HBRUSH brush) {
    struct dc *d = getdc(h);
    struct gdiobj *b;
    if ((ULONG_PTR)brush > 0 && (ULONG_PTR)brush <= COLOR_MENUHILIGHT + 1) {
        b = NULL; /* Colores del sistema: user32 ya los cambió por un pincel. */
    } else {
        b = obj(brush, T_BRUSH);
    }
    if (d == NULL || r == NULL || b == NULL) return 0;
    if (!b->null) fill(d, r->left, r->top, r->right, r->bottom, px(b->color));
    return 1;
}

/* Puntos ARGB (alfa en el byte alto, sin premultiplicar) mezclados sobre el
 * DC: los íconos de las listas de imágenes (comctl32). flags & 1: en gris y
 * más claros (botón desactivado). */
BOOL WINAPI MoneDrawPixels(HDC h, int x, int y, int w, int hh, const DWORD *argb, int pitch, DWORD flags) {
    struct dc *d = getdc(h);
    if (d == NULL || argb == NULL || w <= 0 || hh <= 0) return FALSE;
    for (int j = 0; j < hh; j++) {
        const DWORD *src = argb + (ptrdiff_t)j * pitch;
        for (int i = 0; i < w; i++) {
            DWORD c = src[i];
            unsigned a = c >> 24;
            if (a == 0) continue;
            if (flags & 1) {
                unsigned g = (((c >> 16) & 0xff) * 30 + ((c >> 8) & 0xff) * 59 + (c & 0xff) * 11) / 100;
                g = 128 + g / 2;
                c = (g << 16) | (g << 8) | g;
                a = a / 2;
            }
            blend_dot(d, x + i, y + j, c & 0xffffff, a);
        }
    }
    return TRUE;
}

/* ---- Objetos ---- */

HGDIOBJ WINAPI GetStockObject(int i) {
    if (i < 0 || i > STOCK_LAST || stock[i].magic != MAGIC) return NULL;
    return (HGDIOBJ)&stock[i];
}

static HGDIOBJ make(int type, COLORREF c, BOOL null, int width) {
    struct gdiobj *o = alloc(OBJ_SIZE); /* Mismo tamaño: obj() lo verifica así. */
    if (o == NULL) return NULL;
    o->magic = MAGIC;
    o->type = type;
    o->color = c;
    o->null = null;
    o->width = width < 1 ? 1 : width > 64 ? 64 : width;
    return (HGDIOBJ)o;
}

HBRUSH WINAPI CreateSolidBrush(COLORREF c) { return (HBRUSH)make(T_BRUSH, c & 0xffffff, FALSE, 1); }

HPEN WINAPI CreatePen(int style, int width, COLORREF c) {
    return (HPEN)make(T_PEN, c & 0xffffff, style == PS_NULL, width);
}

static BOOL same_name(LPCWSTR a, const char *b) {
    for (; *a && *b; a++, b++) {
        WCHAR x = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a;
        char y = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
        if (x != (WCHAR)y) return FALSE;
    }
    return *a == 0 && *b == 0;
}

/* Qué letra de MONE usar para lo que pide el programa: las de ancho fijo
 * conocidas usan la de 8x16; las demás, MONE Letra del tamaño más
 * cercano (12, 14, 18 o 24) en normal o negrita. */
static const struct letra *pick_letra(int height, int weight, DWORD pitch, LPCWSTR face) {
    static const char *const fixed[] = { "Courier", "Courier New", "Consolas", "Terminal", "Lucida Console",
                                         "Fixedsys", "Cascadia Mono", "System Fixed" };
    if ((pitch & 3) == FIXED_PITCH) return NULL;
    for (size_t i = 0; face != NULL && i < sizeof(fixed) / sizeof(fixed[0]); i++) {
        if (same_name(face, fixed[i])) return NULL;
    }
    /* Alto negativo: tamaño de la letra; positivo: alto de la línea (~1.12 veces). */
    int em = height < 0 ? -height : height > 0 ? height * 9 / 10 : 14;
    BOOL bold = weight >= FW_SEMIBOLD;
    if (em <= 12) return bold ? &letra_b12 : &letra_r12;
    if (em <= 15) return bold ? &letra_b14 : &letra_r14;
    if (em <= 20) return bold ? &letra_b18 : &letra_r18;
    return bold ? &letra_b24 : &letra_r24;
}

static HFONT make_font(const struct letra *l) {
    struct gdiobj *g = (struct gdiobj *)make(T_FONT, 0, FALSE, 1);
    if (g != NULL) g->letra = l;
    return (HFONT)g;
}

HFONT WINAPI CreateFontIndirectW(const LOGFONTW *lf) {
    if (lf == NULL) return NULL;
    WCHAR face[LF_FACESIZE + 1];
    CopyMemory(face, lf->lfFaceName, sizeof(lf->lfFaceName));
    face[LF_FACESIZE] = 0;
    return make_font(pick_letra(lf->lfHeight, lf->lfWeight, lf->lfPitchAndFamily, face));
}

HFONT WINAPI CreateFontW(int h, int w, int esc, int ori, int weight, DWORD it, DWORD ul, DWORD so, DWORD cs,
                         DWORD op, DWORD cp, DWORD q, DWORD pf, LPCWSTR face) {
    (void)w; (void)esc; (void)ori; (void)it; (void)ul; (void)so; (void)cs; (void)op; (void)cp; (void)q;
    return make_font(pick_letra(h, weight, pf, face));
}

HFONT WINAPI CreateFontIndirectA(const LOGFONTA *lf) {
    if (lf == NULL) return NULL;
    WCHAR face[LF_FACESIZE + 1];
    int n = MultiByteToWideChar(CP_ACP, 0, lf->lfFaceName, -1, face, LF_FACESIZE);
    face[n > 0 ? n - 1 : 0] = 0;
    return make_font(pick_letra(lf->lfHeight, lf->lfWeight, lf->lfPitchAndFamily, face));
}

HFONT WINAPI CreateFontA(int h, int w, int esc, int ori, int weight, DWORD it, DWORD ul, DWORD so, DWORD cs,
                         DWORD op, DWORD cp, DWORD q, DWORD pf, LPCSTR face) {
    LOGFONTA lf;
    ZeroMemory(&lf, sizeof(lf));
    lf.lfHeight = h; lf.lfWidth = w; lf.lfEscapement = esc; lf.lfOrientation = ori; lf.lfWeight = weight;
    lf.lfItalic = (BYTE)it; lf.lfUnderline = (BYTE)ul; lf.lfStrikeOut = (BYTE)so; lf.lfCharSet = (BYTE)cs;
    lf.lfOutPrecision = (BYTE)op; lf.lfClipPrecision = (BYTE)cp; lf.lfQuality = (BYTE)q; lf.lfPitchAndFamily = (BYTE)pf;
    for (int i = 0; face != NULL && face[i] && i < LF_FACESIZE - 1; i++) lf.lfFaceName[i] = face[i];
    return CreateFontIndirectA(&lf);
}

HGDIOBJ WINAPI SelectObject(HDC h, HGDIOBJ o) {
    struct dc *d = getdc(h);
    struct gdiobj *g = obj(o, 0);
    if (d == NULL || g == NULL) return NULL;
    struct gdiobj *old;
    switch (g->type) {
    case T_BRUSH: old = d->brush; d->brush = g; break;
    case T_PEN: old = d->pen; d->pen = g; break;
    case T_FONT: old = d->font; d->font = g; break;
    case T_BITMAP: {
        struct bitmap *b = (struct bitmap *)g;
        if (d->obj.type != T_MEMDC || (b->selected != NULL && b->selected != d)) return NULL;
        old = d->bitmap != NULL ? &d->bitmap->obj : NULL;
        if (d->bitmap != NULL) d->bitmap->selected = NULL;
        d->bitmap = b;
        b->selected = d;
        d->bits = b->top;
        d->w = b->w;
        d->h = b->h;
        d->stride = b->stride;
        d->clip = (RECT){ 0, 0, b->w, b->h };
        break;
    }
    default: return NULL;
    }
    return (HGDIOBJ)old;
}

BOOL WINAPI DeleteObject(HGDIOBJ o) {
    struct gdiobj *g = obj(o, 0);
    if (g == NULL || g->type == T_DC || g->type == T_MEMDC) return FALSE;
    if (g->stock) return TRUE;
    if (g->type == T_BITMAP) {
        struct bitmap *b = (struct bitmap *)g;
        if (b->selected != NULL) return FALSE; /* Como en Windows: primero hay que soltarla. */
        if (b->mem != NULL) VirtualFree(b->mem, 0, MEM_RELEASE);
    }
    g->magic = 0;
    return HeapFree(GetProcessHeap(), 0, g);
}

DWORD WINAPI GetObjectType(HGDIOBJ o) {
    struct gdiobj *g = obj(o, 0);
    return g == NULL ? 0 : (DWORD)g->type;
}

/* ---- Estado del DC ---- */

COLORREF WINAPI SetTextColor(HDC h, COLORREF c) {
    struct dc *d = getdc(h);
    if (d == NULL) return CLR_INVALID;
    COLORREF old = d->text;
    d->text = c & 0xffffff;
    return old;
}

COLORREF WINAPI GetTextColor(HDC h) { struct dc *d = getdc(h); return d ? d->text : CLR_INVALID; }

COLORREF WINAPI SetBkColor(HDC h, COLORREF c) {
    struct dc *d = getdc(h);
    if (d == NULL) return CLR_INVALID;
    COLORREF old = d->bk;
    d->bk = c & 0xffffff;
    return old;
}

COLORREF WINAPI GetBkColor(HDC h) { struct dc *d = getdc(h); return d ? d->bk : CLR_INVALID; }

int WINAPI SetBkMode(HDC h, int mode) {
    struct dc *d = getdc(h);
    if (d == NULL || (mode != OPAQUE && mode != TRANSPARENT)) return 0;
    int old = d->bkmode;
    d->bkmode = mode;
    return old;
}

COLORREF WINAPI SetDCBrushColor(HDC h, COLORREF c) {
    if (getdc(h) == NULL) return CLR_INVALID;
    COLORREF old = stock[DC_BRUSH].color;
    stock[DC_BRUSH].color = c & 0xffffff;
    return old;
}

COLORREF WINAPI SetDCPenColor(HDC h, COLORREF c) {
    if (getdc(h) == NULL) return CLR_INVALID;
    COLORREF old = stock[DC_PEN].color;
    stock[DC_PEN].color = c & 0xffffff;
    return old;
}

int WINAPI GetDeviceCaps(HDC h, int index) {
    struct dc *d = getdc(h);
    switch (index) {
    case LOGPIXELSX: case LOGPIXELSY: return 96;
    case BITSPIXEL: return 32;
    case PLANES: return 1;
    case HORZRES: return d ? d->w : 0;
    case VERTRES: return d ? d->h : 0;
    case NUMCOLORS: return -1;
    case RASTERCAPS: return 0;
    default: return 0;
    }
}

/* ---- Texto ---- */

static const struct letra *dc_letra(struct dc *d) { return d->font != NULL ? d->font->letra : NULL; }

/* Glifo de 8x16 (ancho fijo, o letra que MONE Letra no tiene): top es la
 * parte de arriba; con escala 2 en los tamaños grandes. */
static void glyph(struct dc *d, int x, int top, uint8_t ch, int scale) {
    const uint8_t *g = gfx_font8x16 + ch * 16;
    DWORD fg = px(d->text);
    for (int gy = 0; gy < FONT_H * scale; gy++) {
        for (int gx = 0; gx < FONT_W * scale; gx++) {
            if (g[gy / scale] & (0x80 >> (gx / scale))) dot(d, x + gx, top + gy, fg);
        }
    }
}

static uint32_t next_cp(LPCWSTR s, UINT n, UINT *i) {
    uint32_t cp = s[*i];
    if (cp >= 0xd800 && cp < 0xdc00 && *i + 1 < n && s[*i + 1] >= 0xdc00 && s[*i + 1] < 0xe000) {
        cp = 0x10000 + ((cp - 0xd800) << 10) + (s[*i + 1] - 0xdc00);
        (*i)++;
    }
    (*i)++;
    return cp;
}

static int advance(const struct letra *l, uint32_t cp) {
    if (l == NULL) return FONT_W;
    const struct letra_glifo *g = letra_glifo(l, cp);
    return g != NULL ? g->avance : l->px >= 24 ? FONT_W * 2 : FONT_W;
}

static int text_width(const struct letra *l, LPCWSTR s, UINT n) {
    int w = 0;
    for (UINT i = 0; i < n;) w += advance(l, next_cp(s, n, &i));
    return w;
}

static int line_height(const struct letra *l) { return l != NULL ? l->alto : FONT_H; }

int WINAPI MoneTextWidth(HFONT f, LPCWSTR s, int n) {
    struct gdiobj *g = f != NULL ? obj(f, T_FONT) : &stock[DEFAULT_GUI_FONT];
    if (g == NULL || s == NULL) return 0;
    if (n < 0) { n = 0; while (s[n]) n++; }
    return text_width(g->letra, s, (UINT)n);
}

int WINAPI MoneFontHeight(HFONT f) {
    struct gdiobj *g = f != NULL ? obj(f, T_FONT) : &stock[DEFAULT_GUI_FONT];
    return line_height(g != NULL ? g->letra : NULL);
}

BOOL WINAPI ExtTextOutW(HDC h, int x, int y, UINT options, const RECT *rect, LPCWSTR s, UINT n, const INT *dx) {
    struct dc *d = getdc(h);
    if (d == NULL) return FALSE;
    if ((options & ETO_OPAQUE) && rect != NULL) fill(d, rect->left, rect->top, rect->right, rect->bottom, px(d->bk));
    if (s == NULL) return n == 0;
    if ((options & ETO_CLIPPED) && rect != NULL) {
        /* Nada del texto sale del rectángulo: se achica el recorte un rato. */
        RECT saved = d->clip, r = { rect->left + d->ox, rect->top + d->oy, rect->right + d->ox, rect->bottom + d->oy };
        intersect(&d->clip, &saved, &r);
        BOOL ok = ExtTextOutW(h, x, y, options & ~(ETO_CLIPPED | ETO_OPAQUE), NULL, s, n, dx);
        d->clip = saved;
        return ok;
    }
    const struct letra *l = dc_letra(d);
    int total = 0, lh = line_height(l);
    if (dx == NULL) total = text_width(l, s, n);
    else for (UINT i = 0; i < n; i++) total += dx[i];
    UINT align = d->align;
    if ((align & TA_CENTER) == TA_CENTER) x -= total / 2;
    else if (align & TA_RIGHT) x -= total;
    if ((align & TA_BASELINE) == TA_BASELINE) y -= l != NULL ? l->ascenso : 12;
    else if (align & TA_BOTTOM) y -= lh;
    if (d->bkmode == OPAQUE) fill(d, x, y, x + total, y + lh, px(d->bk));
    DWORD fg = px(d->text);
    int start = x;
    for (UINT i = 0; i < n;) {
        UINT at = i;
        uint32_t cp = next_cp(s, n, &i);
        const struct letra_glifo *g = l != NULL ? letra_glifo(l, cp) : NULL;
        if (g != NULL) {
            const uint8_t *a = l->alfa + g->datos;
            int base = y + l->ascenso;
            for (int gy = 0; gy < g->h; gy++) {
                for (int gx = 0; gx < g->w; gx++) {
                    unsigned v = a[gy * g->w + gx];
                    if (v != 0) blend_dot(d, x + g->x + gx, base + g->y + gy, fg, v);
                }
            }
        } else {
            int scale = l != NULL && l->px >= 24 ? 2 : 1;
            glyph(d, x, y + (lh - FONT_H * scale) / 2, to_cp437(cp), scale);
        }
        x += dx != NULL ? dx[at] : advance(l, cp);
    }
    if (align & TA_UPDATECP) d->pos.x = start + total;
    return TRUE;
}

UINT WINAPI SetTextAlign(HDC h, UINT align) {
    struct dc *d = getdc(h);
    if (d == NULL) return GDI_ERROR;
    UINT old = d->align;
    d->align = align;
    return old;
}

UINT WINAPI GetTextAlign(HDC h) {
    struct dc *d = getdc(h);
    return d != NULL ? d->align : GDI_ERROR;
}

BOOL WINAPI TextOutW(HDC h, int x, int y, LPCWSTR s, int n) {
    return n >= 0 && ExtTextOutW(h, x, y, 0, NULL, s, (UINT)n, NULL);
}

static WCHAR *widen(LPCSTR s, int n, int *out) {
    int len = MultiByteToWideChar(CP_ACP, 0, s, n, NULL, 0);
    WCHAR *w = alloc((size_t)(len + 1) * sizeof(WCHAR));
    if (w == NULL) return NULL;
    MultiByteToWideChar(CP_ACP, 0, s, n, w, len);
    *out = len;
    return w;
}

BOOL WINAPI TextOutA(HDC h, int x, int y, LPCSTR s, int n) {
    if (n < 0 || s == NULL) return FALSE;
    if (n == 0) return TRUE;
    int len;
    WCHAR *w = widen(s, n, &len);
    if (w == NULL) return FALSE;
    BOOL ok = TextOutW(h, x, y, w, len);
    HeapFree(GetProcessHeap(), 0, w);
    return ok;
}

BOOL WINAPI ExtTextOutA(HDC h, int x, int y, UINT options, const RECT *rect, LPCSTR s, UINT n, const INT *dx) {
    if (s == NULL || n == 0) return ExtTextOutW(h, x, y, options, rect, NULL, 0, dx);
    int len;
    WCHAR *w = widen(s, (int)n, &len);
    if (w == NULL) return FALSE;
    BOOL ok = ExtTextOutW(h, x, y, options, rect, w, (UINT)len, NULL);
    HeapFree(GetProcessHeap(), 0, w);
    return ok;
}

static const struct letra *letra_of(HDC h) {
    struct dc *d = getdc(h);
    return d != NULL ? dc_letra(d) : stock[DEFAULT_GUI_FONT].letra;
}

BOOL WINAPI GetTextExtentPoint32W(HDC h, LPCWSTR s, int n, LPSIZE size) {
    if (size == NULL || n < 0 || (s == NULL && n > 0)) return FALSE;
    const struct letra *l = letra_of(h);
    size->cx = text_width(l, s, (UINT)n);
    size->cy = line_height(l);
    return TRUE;
}

BOOL WINAPI GetTextExtentPoint32A(HDC h, LPCSTR s, int n, LPSIZE size) {
    if (size == NULL || n < 0 || (s == NULL && n > 0)) return FALSE;
    if (n == 0) return GetTextExtentPoint32W(h, L"", 0, size);
    int len;
    WCHAR *w = widen(s, n, &len);
    if (w == NULL) return FALSE;
    BOOL ok = GetTextExtentPoint32W(h, w, len, size);
    HeapFree(GetProcessHeap(), 0, w);
    return ok;
}

BOOL WINAPI GetTextExtentPointW(HDC h, LPCWSTR s, int n, LPSIZE size) { return GetTextExtentPoint32W(h, s, n, size); }
BOOL WINAPI GetTextExtentPointA(HDC h, LPCSTR s, int n, LPSIZE size) { return GetTextExtentPoint32A(h, s, n, size); }

/* Cuántas letras caben en max puntos, y dónde termina cada una. */
BOOL WINAPI GetTextExtentExPointW(HDC h, LPCWSTR s, int n, int max, LPINT fit, LPINT dx, LPSIZE size) {
    if (size == NULL || n < 0 || (s == NULL && n > 0)) return FALSE;
    const struct letra *l = letra_of(h);
    int w = 0, count = 0;
    for (UINT i = 0; i < (UINT)n;) {
        UINT at = i;
        w += advance(l, next_cp(s, (UINT)n, &i));
        if (fit != NULL && w <= max) count = (int)i;
        if (dx != NULL) { for (UINT k = at; k < i; k++) dx[k] = w; }
    }
    if (fit != NULL) *fit = count;
    size->cx = w;
    size->cy = line_height(l);
    return TRUE;
}

BOOL WINAPI GetCharWidth32W(HDC h, UINT first, UINT last, LPINT out) {
    if (out == NULL || last < first || last - first > 0x10000) return FALSE;
    const struct letra *l = letra_of(h);
    for (UINT c = first; c <= last; c++) out[c - first] = advance(l, c);
    return TRUE;
}

BOOL WINAPI GetCharWidthW(HDC h, UINT first, UINT last, LPINT out) { return GetCharWidth32W(h, first, last, out); }

BOOL WINAPI GetTextMetricsW(HDC h, LPTEXTMETRICW tm) {
    if (tm == NULL) return FALSE;
    const struct letra *l = letra_of(h);
    ZeroMemory(tm, sizeof(*tm));
    if (l == NULL) {
        tm->tmHeight = FONT_H;
        tm->tmAscent = 12;
        tm->tmDescent = 4;
        tm->tmAveCharWidth = FONT_W;
        tm->tmMaxCharWidth = FONT_W;
        tm->tmWeight = FW_NORMAL;
        tm->tmPitchAndFamily = FF_MODERN; /* Sin TMPF_FIXED_PITCH: ancho fijo (así lo marca Windows). */
    } else {
        int widest = 0;
        for (int i = 0; i < l->n; i++) if (l->glifos[i].avance > widest) widest = l->glifos[i].avance;
        tm->tmHeight = l->alto;
        tm->tmAscent = l->ascenso;
        tm->tmDescent = l->alto - l->ascenso;
        tm->tmAveCharWidth = advance(l, 'x');
        tm->tmMaxCharWidth = widest;
        tm->tmWeight = l->negrita ? FW_BOLD : FW_NORMAL;
        tm->tmPitchAndFamily = TMPF_FIXED_PITCH | TMPF_VECTOR | TMPF_TRUETYPE | FF_SWISS;
    }
    tm->tmFirstChar = 0x20;
    tm->tmLastChar = 0xff;
    tm->tmDefaultChar = '?';
    tm->tmBreakChar = ' ';
    tm->tmCharSet = ANSI_CHARSET;
    return TRUE;
}

BOOL WINAPI GetTextMetricsA(HDC h, LPTEXTMETRICA tm) {
    TEXTMETRICW w;
    if (tm == NULL || !GetTextMetricsW(h, &w)) return FALSE;
    ZeroMemory(tm, sizeof(*tm));
    tm->tmHeight = w.tmHeight;
    tm->tmAscent = w.tmAscent;
    tm->tmDescent = w.tmDescent;
    tm->tmAveCharWidth = w.tmAveCharWidth;
    tm->tmMaxCharWidth = w.tmMaxCharWidth;
    tm->tmWeight = w.tmWeight;
    tm->tmFirstChar = 0x20;
    tm->tmLastChar = (BYTE)0xff;
    tm->tmDefaultChar = '?';
    tm->tmBreakChar = ' ';
    tm->tmPitchAndFamily = w.tmPitchAndFamily;
    tm->tmCharSet = w.tmCharSet;
    return TRUE;
}

int WINAPI GetTextFaceW(HDC h, int n, LPWSTR out) {
    LPCWSTR name = letra_of(h) != NULL ? L"MONE Letra" : L"Terminal";
    int len = 0;
    while (name[len]) len++;
    if (out == NULL) return len + 1;
    if (n <= 0) return 0;
    int k = len < n - 1 ? len : n - 1;
    for (int i = 0; i < k; i++) out[i] = name[i];
    out[k] = 0;
    return k;
}

/* ---- Figuras ---- */

BOOL WINAPI SetPixelV(HDC h, int x, int y, COLORREF c) {
    struct dc *d = getdc(h);
    if (d == NULL) return FALSE;
    dot(d, x, y, px(c));
    return TRUE;
}

COLORREF WINAPI SetPixel(HDC h, int x, int y, COLORREF c) {
    return SetPixelV(h, x, y, c) ? (c & 0xffffff) : (COLORREF)-1;
}

COLORREF WINAPI GetPixel(HDC h, int x, int y) {
    struct dc *d = getdc(h);
    if (d == NULL) return CLR_INVALID;
    x += d->ox;
    y += d->oy;
    if (x < d->clip.left || x >= d->clip.right || y < d->clip.top || y >= d->clip.bottom) return CLR_INVALID;
    DWORD v = row(d, y)[x];
    return RGB((v >> 16) & 0xff, (v >> 8) & 0xff, v & 0xff);
}

BOOL WINAPI MoveToEx(HDC h, int x, int y, LPPOINT old) {
    struct dc *d = getdc(h);
    if (d == NULL) return FALSE;
    if (old != NULL) *old = d->pos;
    d->pos.x = x;
    d->pos.y = y;
    return TRUE;
}

static void pen_dot(struct dc *d, int x, int y) {
    int w = d->pen->width;
    if (w <= 1) dot(d, x, y, px(d->pen->color));
    else fill(d, x - w / 2, y - w / 2, x - w / 2 + w, y - w / 2 + w, px(d->pen->color));
}

BOOL WINAPI LineTo(HDC h, int x, int y) {
    struct dc *d = getdc(h);
    if (d == NULL) return FALSE;
    if (!d->pen->null) {
        /* Bresenham, sin dibujar el último punto (como Windows). */
        int x0 = d->pos.x, y0 = d->pos.y;
        int dx = x > x0 ? x - x0 : x0 - x, sx = x0 < x ? 1 : -1;
        int dy = y > y0 ? y0 - y : y - y0, sy = y0 < y ? 1 : -1;
        int err = dx + dy;
        int guard = 0;
        while ((x0 != x || y0 != y) && guard++ < 70000) {
            pen_dot(d, x0, y0);
            int e2 = 2 * err;
            if (e2 >= dy) { err += dy; x0 += sx; }
            if (e2 <= dx) { err += dx; y0 += sy; }
        }
    }
    d->pos.x = x;
    d->pos.y = y;
    return TRUE;
}

BOOL WINAPI Rectangle(HDC h, int l, int t, int r, int b) {
    struct dc *d = getdc(h);
    if (d == NULL) return FALSE;
    if (r < l) { int k = l; l = r; r = k; }
    if (b < t) { int k = t; t = b; b = k; }
    if (!d->brush->null) fill(d, l, t, r, b, px(d->brush->color));
    if (!d->pen->null) {
        int w = d->pen->width;
        DWORD c = px(d->pen->color);
        fill(d, l, t, r, t + w, c);
        fill(d, l, b - w, r, b, c);
        fill(d, l, t, l + w, b, c);
        fill(d, r - w, t, r, b, c);
    }
    return TRUE;
}

BOOL WINAPI Ellipse(HDC h, int l, int t, int r, int b) {
    struct dc *d = getdc(h);
    if (d == NULL) return FALSE;
    if (r < l) { int k = l; l = r; r = k; }
    if (b < t) { int k = t; t = b; b = k; }
    if (r - l > 8192 || b - t > 8192) return FALSE;
    /* Fila por fila: el ancho de la elipse a esa altura. */
    double a = (r - l) / 2.0, bb = (b - t) / 2.0, cx = l + a, cy = t + bb;
    int w = d->pen->null ? 0 : d->pen->width;
    for (int y = t; y < b; y++) {
        double dy = (y + 0.5 - cy) / bb;
        double k = 1 - dy * dy;
        if (k <= 0) continue;
        /* Raíz cuadrada con Newton, sin biblioteca de C. */
        double s = k;
        for (int i = 0; i < 20; i++) s = 0.5 * (s + k / s);
        int half = (int)(a * s + 0.5);
        int x0 = (int)(cx - half + 0.5), x1 = (int)(cx + half + 0.5);
        if (!d->brush->null) fill(d, x0, y, x1, y + 1, px(d->brush->color));
        if (w > 0) {
            fill(d, x0, y, x0 + w, y + 1, px(d->pen->color));
            fill(d, x1 - w, y, x1, y + 1, px(d->pen->color));
            if (y < t + w || y >= b - w) fill(d, x0, y, x1, y + 1, px(d->pen->color));
        }
    }
    return TRUE;
}

BOOL WINAPI RoundRect(HDC h, int l, int t, int r, int b, int w, int hh) {
    (void)w; (void)hh;
    return Rectangle(h, l, t, r, b);
}

BOOL WINAPI PatBlt(HDC h, int x, int y, int w, int hh, DWORD rop) {
    struct dc *d = getdc(h);
    if (d == NULL) return FALSE;
    DWORD c;
    if (rop == WHITENESS) c = 0xffffff;
    else if (rop == BLACKNESS) c = 0;
    else if (rop == PATCOPY) { if (d->brush->null) return TRUE; c = px(d->brush->color); }
    else return FALSE;
    fill(d, x, y, x + w, y + hh, c);
    return TRUE;
}

/* ---- Imágenes ---- */

static DWORD default_pixel;
static struct bitmap default_bitmap = { { MAGIC, T_BITMAP, TRUE, 0, FALSE, 1, NULL }, 1, 1, &default_pixel, 4, NULL, FALSE, NULL };


/* Una imagen nueva de w x h, en blanco y negro (negro). top_down: si no,
 * las filas quedan de abajo hacia arriba en la memoria, como una DIB. */
static struct bitmap *new_bitmap(int w, int h, BOOL top_down, BOOL section) {
    if (w <= 0 || h <= 0 || w > MAX_BITMAP_SIDE || h > MAX_BITMAP_SIDE || (unsigned)w * (unsigned)h > MAX_BITMAP_PIXELS) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    struct bitmap *b = alloc(OBJ_SIZE);
    if (b == NULL) return NULL;
    b->mem = VirtualAlloc(NULL, (SIZE_T)w * (SIZE_T)h * 4, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (b->mem == NULL) {
        HeapFree(GetProcessHeap(), 0, b);
        return NULL;
    }
    b->obj.magic = MAGIC;
    b->obj.type = T_BITMAP;
    b->w = w;
    b->h = h;
    b->section = section;
    if (top_down) {
        b->top = b->mem;
        b->stride = (ptrdiff_t)w * 4;
    } else {
        b->top = (DWORD *)b->mem + (size_t)(h - 1) * (size_t)w;
        b->stride = -(ptrdiff_t)w * 4;
    }
    return b;
}

HDC WINAPI CreateCompatibleDC(HDC h) {
    (void)h;
    struct dc *d = alloc(OBJ_SIZE);
    if (d == NULL) return NULL;
    d->obj.magic = MAGIC;
    d->obj.type = T_MEMDC;
    d->bits = default_bitmap.top;
    d->w = 1;
    d->h = 1;
    d->stride = 4;
    d->bitmap = &default_bitmap;
    d->clip = (RECT){ 0, 0, 1, 1 };
    d->text = RGB(0, 0, 0);
    d->bk = RGB(255, 255, 255);
    d->bkmode = OPAQUE;
    d->brush = &stock[WHITE_BRUSH];
    d->pen = &stock[BLACK_PEN];
    d->font = &stock[SYSTEM_FONT];
    return (HDC)d;
}

BOOL WINAPI DeleteDC(HDC h) {
    struct dc *d = getdc(h);
    if (d == NULL) return FALSE;
    if (d->bitmap == &default_bitmap) d->bitmap = NULL;
    return MoneDeleteDC(h);
}

HBITMAP WINAPI CreateCompatibleBitmap(HDC h, int w, int hh) {
    (void)h;
    struct bitmap *b = new_bitmap(w, hh, TRUE, FALSE);
    return b ? (HBITMAP)b : NULL;
}

HBITMAP WINAPI CreateBitmap(int w, int h, UINT planes, UINT bpp, const void *bits) {
    if (planes != 1) return NULL;
    struct bitmap *b = new_bitmap(w, h, TRUE, FALSE);
    if (b == NULL) return NULL;
    if (bits != NULL) {
        const BYTE *src = bits;
        for (int y = 0; y < h; y++) {
            DWORD *dst = (DWORD *)((char *)b->top + (ptrdiff_t)y * b->stride);
            if (bpp == 32) {
                CopyMemory(dst, src + (size_t)y * (size_t)w * 4, (size_t)w * 4);
            } else if (bpp == 1) { /* Filas alineadas a 2 bytes. */
                size_t pitch = ((size_t)w + 15) / 16 * 2;
                for (int x = 0; x < w; x++) dst[x] = (src[(size_t)y * pitch + x / 8] & (0x80 >> (x % 8))) ? 0xffffff : 0;
            }
        }
    }
    return (HBITMAP)b;
}

/* Lee una DIB (encabezado, colores y puntos) y la pasa a 32 bits. size: los
 * bytes que hay desde info (para no leer de más); bits NULL = los puntos
 * siguen a los colores. */
static struct bitmap *from_dib(const BITMAPINFO *info, size_t size, const void *bits, size_t bits_size) {
    if (info == NULL || size < sizeof(BITMAPINFOHEADER)) return NULL;
    BITMAPINFOHEADER hd;
    CopyMemory(&hd, info, sizeof(hd));
    if (hd.biSize < sizeof(BITMAPINFOHEADER) || hd.biSize > size || hd.biPlanes != 1) return NULL;
    int w = hd.biWidth, h = hd.biHeight;
    BOOL top_down = h < 0;
    if (h == (int)0x80000000) return NULL;
    if (top_down) h = -h;
    int bpp = hd.biBitCount;
    if (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 24 && bpp != 32) return NULL;
    if (hd.biCompression != BI_RGB && !(hd.biCompression == BI_BITFIELDS && bpp == 32)) return NULL;
    size_t colors = 0;
    if (bpp <= 8) colors = hd.biClrUsed != 0 && hd.biClrUsed < (1u << bpp) ? hd.biClrUsed : (1u << bpp);
    size_t table = hd.biSize + (hd.biCompression == BI_BITFIELDS && hd.biSize == sizeof(BITMAPINFOHEADER) ? 12 : 0);
    if (table + colors * 4 > size) return NULL;
    const RGBQUAD *pal = (const RGBQUAD *)((const BYTE *)info + table);
    if (bits == NULL) {
        bits = (const BYTE *)info + table + colors * 4;
        bits_size = size - table - colors * 4;
    }
    struct bitmap *b = new_bitmap(w, h, TRUE, FALSE);
    if (b == NULL) return NULL;
    size_t stride = (((size_t)w * (size_t)bpp + 31) / 32) * 4;
    if (stride * (size_t)h > bits_size) {
        b->selected = NULL;
        VirtualFree(b->mem, 0, MEM_RELEASE);
        HeapFree(GetProcessHeap(), 0, b);
        return NULL;
    }
    for (int y = 0; y < h; y++) {
        const BYTE *src = (const BYTE *)bits + (size_t)(top_down ? y : h - 1 - y) * stride;
        DWORD *dst = (DWORD *)((char *)b->top + (ptrdiff_t)y * b->stride);
        for (int x = 0; x < w; x++) {
            DWORD v;
            if (bpp == 32) v = ((const DWORD *)src)[x] & 0xffffff;
            else if (bpp == 24) v = ((DWORD)src[x * 3 + 2] << 16) | ((DWORD)src[x * 3 + 1] << 8) | src[x * 3];
            else {
                size_t i = bpp == 8 ? src[x] : bpp == 4 ? (src[x / 2] >> (x % 2 ? 0 : 4)) & 15 : (src[x / 8] >> (7 - x % 8)) & 1;
                if (i >= colors) i = 0;
                v = ((DWORD)pal[i].rgbRed << 16) | ((DWORD)pal[i].rgbGreen << 8) | pal[i].rgbBlue;
            }
            dst[x] = v;
        }
    }
    return b;
}

HBITMAP WINAPI MoneBitmapFromDIB(const BITMAPINFO *info, SIZE_T size) {
    return (HBITMAP)from_dib(info, size, NULL, 0);
}

HBITMAP WINAPI CreateDIBSection(HDC h, const BITMAPINFO *info, UINT usage, void **bits, HANDLE section, DWORD offset) {
    (void)h; (void)usage; (void)offset;
    if (bits != NULL) *bits = NULL;
    if (info == NULL || section != NULL) return NULL;
    const BITMAPINFOHEADER *hd = &info->bmiHeader;
    /* Solo 32 bits por punto: el programa escribe directo en la memoria. */
    if (hd->biBitCount != 32 || (hd->biCompression != BI_RGB && hd->biCompression != BI_BITFIELDS)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    int w = hd->biWidth, hh = hd->biHeight;
    if (hh == (int)0x80000000) return NULL;
    struct bitmap *b = new_bitmap(w, hh < 0 ? -hh : hh, hh < 0, TRUE);
    if (b == NULL) return NULL;
    if (bits != NULL) *bits = b->mem;
    return (HBITMAP)b;
}

int WINAPI GetObjectW(HGDIOBJ h, int size, LPVOID out) {
    struct gdiobj *g = obj(h, 0);
    if (g == NULL) return 0;
    if (g->type == T_BITMAP) {
        struct bitmap *b = (struct bitmap *)g;
        BITMAP bm = { 0, b->w, b->h, b->w * 4, 1, 32, b->section ? b->mem : NULL };
        if (out == NULL) return b->section ? sizeof(DIBSECTION) : sizeof(BITMAP);
        if (b->section && size >= (int)sizeof(DIBSECTION)) {
            DIBSECTION ds;
            ZeroMemory(&ds, sizeof(ds));
            ds.dsBm = bm;
            ds.dsBmih.biSize = sizeof(BITMAPINFOHEADER);
            ds.dsBmih.biWidth = b->w;
            ds.dsBmih.biHeight = b->stride < 0 ? b->h : -b->h;
            ds.dsBmih.biPlanes = 1;
            ds.dsBmih.biBitCount = 32;
            CopyMemory(out, &ds, sizeof(ds));
            return sizeof(DIBSECTION);
        }
        if (size < (int)sizeof(BITMAP)) return 0;
        CopyMemory(out, &bm, sizeof(bm));
        return sizeof(BITMAP);
    }
    if (g->type == T_BRUSH && out != NULL && size >= (int)sizeof(LOGBRUSH)) {
        LOGBRUSH lb = { g->null ? BS_NULL : BS_SOLID, g->color, 0 };
        CopyMemory(out, &lb, sizeof(lb));
        return sizeof(LOGBRUSH);
    }
    if (g->type == T_PEN && out != NULL && size >= (int)sizeof(LOGPEN)) {
        LOGPEN lp = { g->null ? PS_NULL : PS_SOLID, { g->width, 0 }, g->color };
        CopyMemory(out, &lp, sizeof(lp));
        return sizeof(LOGPEN);
    }
    return 0;
}

int WINAPI GetObjectA(HGDIOBJ h, int size, LPVOID out) { return GetObjectW(h, size, out); }

HGDIOBJ WINAPI GetCurrentObject(HDC h, UINT type) {
    struct dc *d = getdc(h);
    if (d == NULL) return NULL;
    switch (type) {
    case OBJ_BRUSH: return (HGDIOBJ)d->brush;
    case OBJ_PEN: return (HGDIOBJ)d->pen;
    case OBJ_FONT: return (HGDIOBJ)d->font;
    case OBJ_BITMAP: return (HGDIOBJ)d->bitmap;
    default: return NULL;
    }
}

static DWORD rop_mix(DWORD dst, DWORD src, DWORD rop) {
    switch (rop) {
    case SRCCOPY: return src;
    case SRCPAINT: return dst | src;
    case SRCAND: return dst & src;
    case SRCINVERT: return dst ^ src;
    case NOTSRCCOPY: return ~src & 0xffffff;
    case DSTINVERT: return ~dst & 0xffffff;
    case BLACKNESS: return 0;
    case WHITENESS: return 0xffffff;
    default: return src;
    }
}

/* Copia (y estira, si hace falta) de src a dst, punto por punto. */
static BOOL blit(struct dc *d, int x, int y, int w, int h, struct dc *s, int sx, int sy, int sw, int sh, DWORD rop) {
    if (w == 0 || h == 0 || sw == 0 || sh == 0) return TRUE;
    if (w < 0 || h < 0 || sw < 0 || sh < 0 || w > MAX_BITMAP_SIDE || h > MAX_BITMAP_SIDE) return FALSE;
    for (int j = 0; j < h; j++) {
        int dy = y + j + d->oy;
        if (dy < d->clip.top || dy >= d->clip.bottom) continue;
        int syy = sy + (int)((long long)j * sh / h) + (s ? s->oy : 0);
        DWORD *out = row(d, dy);
        const DWORD *in = NULL;
        if (s != NULL) {
            if (syy < s->clip.top || syy >= s->clip.bottom) continue;
            in = row(s, syy);
        }
        for (int i = 0; i < w; i++) {
            int dx = x + i + d->ox;
            if (dx < d->clip.left || dx >= d->clip.right) continue;
            DWORD v = 0;
            if (s != NULL) {
                int sxx = sx + (int)((long long)i * sw / w) + s->ox;
                if (sxx < s->clip.left || sxx >= s->clip.right) continue;
                v = in[sxx];
            }
            out[dx] = rop_mix(out[dx], v, rop);
        }
    }
    return TRUE;
}

BOOL WINAPI BitBlt(HDC dst, int x, int y, int w, int h, HDC src, int sx, int sy, DWORD rop) {
    struct dc *d = getdc(dst), *s = getdc(src);
    if (d == NULL) return FALSE;
    if (rop == PATCOPY || rop == BLACKNESS || rop == WHITENESS) return PatBlt(dst, x, y, w, h, rop);
    if (s == NULL) return FALSE;
    return blit(d, x, y, w, h, s, sx, sy, w, h, rop);
}

BOOL WINAPI StretchBlt(HDC dst, int x, int y, int w, int h, HDC src, int sx, int sy, int sw, int sh, DWORD rop) {
    struct dc *d = getdc(dst), *s = getdc(src);
    if (d == NULL || s == NULL) return FALSE;
    return blit(d, x, y, w, h, s, sx, sy, sw, sh, rop);
}

int WINAPI SetStretchBltMode(HDC h, int mode) { (void)h; (void)mode; return COLORONCOLOR; }

int WINAPI StretchDIBits(HDC dst, int x, int y, int w, int h, int sx, int sy, int sw, int sh, const void *bits,
                         const BITMAPINFO *info, UINT usage, DWORD rop) {
    (void)usage;
    struct dc *d = getdc(dst);
    if (d == NULL || info == NULL || bits == NULL) return 0;
    const BITMAPINFOHEADER *hd = &info->bmiHeader;
    int rows = hd->biHeight < 0 ? -hd->biHeight : hd->biHeight;
    size_t stride = (((size_t)hd->biWidth * hd->biBitCount + 31) / 32) * 4;
    size_t colors = hd->biBitCount <= 8 ? (hd->biClrUsed ? hd->biClrUsed : (1u << hd->biBitCount)) : 0;
    if (colors > 256) return 0;
    struct bitmap *b = from_dib(info, hd->biSize + colors * 4 + (hd->biCompression == BI_BITFIELDS ? 12 : 0), bits,
                                stride * (size_t)rows);
    if (b == NULL) return 0;
    struct dc tmp;
    ZeroMemory(&tmp, sizeof(tmp));
    tmp.bits = b->top;
    tmp.w = b->w;
    tmp.h = b->h;
    tmp.stride = b->stride;
    tmp.clip = (RECT){ 0, 0, b->w, b->h };
    /* (sx, sy) cuentan desde abajo en una DIB de abajo hacia arriba. */
    if (hd->biHeight > 0) sy = b->h - sy - sh;
    blit(d, x, y, w, h, &tmp, sx, sy, sw, sh, rop);
    VirtualFree(b->mem, 0, MEM_RELEASE);
    HeapFree(GetProcessHeap(), 0, b);
    return sh;
}

int WINAPI SetDIBitsToDevice(HDC dst, int x, int y, DWORD w, DWORD h, int sx, int sy, UINT start, UINT lines,
                             const void *bits, const BITMAPINFO *info, UINT usage) {
    (void)start; (void)lines;
    if (w > MAX_BITMAP_SIDE || h > MAX_BITMAP_SIDE) return 0;
    return StretchDIBits(dst, x, y, (int)w, (int)h, sx, sy, (int)w, (int)h, bits, info, usage, SRCCOPY);
}

/* Sin biblioteca de C: el compilador las usa para copiar estructuras. */
void *memcpy(void *d, const void *src, size_t n) {
    unsigned char *a = d;
    const unsigned char *b = src;
    while (n--) *a++ = *b++;
    return d;
}

void *memset(void *d, int c, size_t n) {
    unsigned char *a = d;
    while (n--) *a++ = (unsigned char)c;
    return d;
}

/* ---- Imprimir: todavía no hay impresoras ---- */

int WINAPI StartDocW(HDC h, const DOCINFOW *di) { (void)h; (void)di; SetLastError(ERROR_NOT_SUPPORTED); return SP_ERROR; }
int WINAPI StartDocA(HDC h, const DOCINFOA *di) { (void)h; (void)di; SetLastError(ERROR_NOT_SUPPORTED); return SP_ERROR; }
int WINAPI EndDoc(HDC h) { (void)h; return SP_ERROR; }
int WINAPI StartPage(HDC h) { (void)h; return SP_ERROR; }
int WINAPI EndPage(HDC h) { (void)h; return SP_ERROR; }
int WINAPI AbortDoc(HDC h) { (void)h; return SP_ERROR; }

/* Solo hay puntos de pantalla (MM_TEXT). */
int WINAPI SetMapMode(HDC h, int mode) { (void)mode; return getdc(h) != NULL ? MM_TEXT : 0; }
int WINAPI GetMapMode(HDC h) { return getdc(h) != NULL ? MM_TEXT : 0; }
