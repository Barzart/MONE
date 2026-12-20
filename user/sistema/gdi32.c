/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* gdi32.dll mínima de MONE: dibujo en la memoria de una ventana con
 * pinceles, plumas y la letra de 8x16 puntos. La user32.dll de MONE crea los
 * "DC" (contextos de dibujo) de cada ventana con MoneCreateDC. */
#define WINGDIAPI
#define _GDI32_
#include <windows.h>
#include "cp437.h"
#include "gdi_mone.h"

extern const uint8_t gfx_font8x16[256 * 16];

#define FONT_W 8
#define FONT_H 16
#define MAGIC 0x4d4f4e45u /* "MONE" */

enum { T_BRUSH = OBJ_BRUSH, T_PEN = OBJ_PEN, T_FONT = OBJ_FONT, T_DC = OBJ_DC };

struct gdiobj {
    DWORD magic;
    int type;
    BOOL stock;
    COLORREF color;
    BOOL null;   /* Pincel o pluma que no dibuja. */
    int width;   /* Plumas. */
};

struct dc {
    struct gdiobj obj;
    DWORD *bits;
    int w, h, pitch;
    int ox, oy;  /* El punto (0, 0) del DC dentro de la imagen. */
    RECT clip;   /* En puntos de la imagen. */
    COLORREF text, bk;
    int bkmode;
    struct gdiobj *brush, *pen, *font;
    POINT pos;
};

static struct gdiobj stock[STOCK_LAST + 1];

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
    if ((char *)o + sizeof(struct dc) > (char *)mbi.BaseAddress + mbi.RegionSize) return NULL;
    if (o->magic != MAGIC || (type != 0 && o->type != type)) return NULL;
    return o;
}

static struct dc *getdc(HDC h) { return (struct dc *)obj(h, T_DC); }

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
    struct dc *d = alloc(sizeof(*d));
    if (d == NULL) return NULL;
    d->obj.magic = MAGIC;
    d->obj.type = T_DC;
    d->bits = bits;
    d->w = w;
    d->h = h;
    d->pitch = pitch;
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
    d->obj.magic = 0;
    return HeapFree(GetProcessHeap(), 0, d);
}

/* Rellena en coordenadas del DC, recortando. */
static void fill(struct dc *d, int l, int t, int r, int b, DWORD color) {
    RECT rc = { l + d->ox, t + d->oy, r + d->ox, b + d->oy }, c;
    if (!intersect(&c, &rc, &d->clip)) return;
    for (int y = c.top; y < c.bottom; y++) {
        DWORD *row = d->bits + (size_t)y * (size_t)d->pitch;
        for (int x = c.left; x < c.right; x++) row[x] = color;
    }
}

static void dot(struct dc *d, int x, int y, DWORD color) {
    x += d->ox;
    y += d->oy;
    if (x >= d->clip.left && x < d->clip.right && y >= d->clip.top && y < d->clip.bottom) {
        d->bits[(size_t)y * (size_t)d->pitch + x] = color;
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

/* ---- Objetos ---- */

HGDIOBJ WINAPI GetStockObject(int i) {
    if (i < 0 || i > STOCK_LAST || stock[i].magic != MAGIC) return NULL;
    return (HGDIOBJ)&stock[i];
}

static HGDIOBJ make(int type, COLORREF c, BOOL null, int width) {
    struct gdiobj *o = alloc(sizeof(struct dc)); /* Mismo tamaño: obj() lo verifica así. */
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

HFONT WINAPI CreateFontIndirectW(const LOGFONTW *lf) {
    (void)lf; /* Por ahora hay una sola letra. */
    return (HFONT)make(T_FONT, 0, FALSE, 1);
}

HFONT WINAPI CreateFontW(int h, int w, int esc, int ori, int weight, DWORD it, DWORD ul, DWORD so, DWORD cs,
                         DWORD op, DWORD cp, DWORD q, DWORD pf, LPCWSTR face) {
    (void)h; (void)w; (void)esc; (void)ori; (void)weight; (void)it; (void)ul; (void)so;
    (void)cs; (void)op; (void)cp; (void)q; (void)pf; (void)face;
    return (HFONT)make(T_FONT, 0, FALSE, 1);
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
    default: return NULL;
    }
    return (HGDIOBJ)old;
}

BOOL WINAPI DeleteObject(HGDIOBJ o) {
    struct gdiobj *g = obj(o, 0);
    if (g == NULL || g->type == T_DC) return FALSE;
    if (g->stock) return TRUE;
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

static void glyph(struct dc *d, int x, int y, uint8_t ch) {
    const uint8_t *g = gfx_font8x16 + ch * 16;
    DWORD fg = px(d->text), bg = px(d->bk);
    for (int gy = 0; gy < FONT_H; gy++) {
        for (int gx = 0; gx < FONT_W; gx++) {
            if (g[gy] & (0x80 >> gx)) dot(d, x + gx, y + gy, fg);
            else if (d->bkmode == OPAQUE) dot(d, x + gx, y + gy, bg);
        }
    }
}

BOOL WINAPI ExtTextOutW(HDC h, int x, int y, UINT options, const RECT *rect, LPCWSTR s, UINT n, const INT *dx) {
    (void)dx;
    struct dc *d = getdc(h);
    if (d == NULL) return FALSE;
    if ((options & ETO_OPAQUE) && rect != NULL) fill(d, rect->left, rect->top, rect->right, rect->bottom, px(d->bk));
    if (s == NULL) return n == 0;
    for (UINT i = 0; i < n; i++) {
        uint32_t cp = s[i];
        if (cp >= 0xd800 && cp < 0xdc00 && i + 1 < n) { /* Par sustituto: una letra fuera del BMP. */
            cp = 0x10000 + ((cp - 0xd800) << 10) + (s[i + 1] - 0xdc00);
            i++;
        }
        glyph(d, x, y, to_cp437(cp));
        x += FONT_W;
    }
    return TRUE;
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

static int letters(LPCWSTR s, int n) {
    int count = 0;
    for (int i = 0; i < n; i++) {
        if (s[i] >= 0xdc00 && s[i] < 0xe000) continue; /* Segunda mitad de un par. */
        count++;
    }
    return count;
}

BOOL WINAPI GetTextExtentPoint32W(HDC h, LPCWSTR s, int n, LPSIZE size) {
    if (size == NULL || n < 0 || (s == NULL && n > 0)) return FALSE;
    (void)h;
    size->cx = letters(s, n) * FONT_W;
    size->cy = FONT_H;
    return TRUE;
}

BOOL WINAPI GetTextExtentPoint32A(HDC h, LPCSTR s, int n, LPSIZE size) {
    if (size == NULL || n < 0 || (s == NULL && n > 0)) return FALSE;
    (void)h;
    size->cx = MultiByteToWideChar(CP_ACP, 0, s, n, NULL, 0) * FONT_W;
    size->cy = FONT_H;
    return TRUE;
}

BOOL WINAPI GetTextExtentPointW(HDC h, LPCWSTR s, int n, LPSIZE size) { return GetTextExtentPoint32W(h, s, n, size); }

BOOL WINAPI GetTextMetricsW(HDC h, LPTEXTMETRICW tm) {
    if (tm == NULL) return FALSE;
    (void)h;
    ZeroMemory(tm, sizeof(*tm));
    tm->tmHeight = FONT_H;
    tm->tmAscent = 12;
    tm->tmDescent = 4;
    tm->tmAveCharWidth = FONT_W;
    tm->tmMaxCharWidth = FONT_W;
    tm->tmWeight = FW_NORMAL;
    tm->tmFirstChar = 0x20;
    tm->tmLastChar = 0xff;
    tm->tmDefaultChar = '?';
    tm->tmBreakChar = ' ';
    tm->tmPitchAndFamily = FF_MODERN;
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
    DWORD v = d->bits[(size_t)y * (size_t)d->pitch + x];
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
