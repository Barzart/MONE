/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Listas de imágenes (ImageList_*) de la comctl32.dll de MONE: muchas
 * imágenes del mismo tamaño (íconos de archivos, botones de barras de
 * herramientas) guardadas juntas con su transparencia. Cada imagen se
 * guarda en puntos ARGB de 32 bits; la máscara de las imágenes viejas (un
 * color que no se dibuja) se pasa a alfa 0 al agregarlas. */
#include "comctl32_int.h"

#define IL_MAGIC 0x4c494d49u
#define MAX_IMAGES 65536

struct imagelist {
    DWORD magic;
    int cx, cy;
    int count, cap, grow;
    UINT flags;
    COLORREF bk;
    DWORD *px;          /* count imágenes de cx * cy puntos, una tras otra. */
};

static struct imagelist *IL(HIMAGELIST h) {
    struct imagelist *il = (struct imagelist *)h;
    if (il == NULL) return NULL;
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(il, &mbi, sizeof(mbi)) == 0 || mbi.State != MEM_COMMIT) return NULL;
    if ((char *)(il + 1) > (char *)mbi.BaseAddress + mbi.RegionSize) return NULL;
    return il->magic == IL_MAGIC ? il : NULL;
}

BOOL imagelist_valid(HIMAGELIST h) { return IL(h) != NULL; }

static DWORD *image(struct imagelist *il, int i) { return il->px + (size_t)i * (size_t)il->cx * (size_t)il->cy; }

static BOOL reserve(struct imagelist *il, int n) {
    if (n <= il->cap) return TRUE;
    if (n > MAX_IMAGES) return FALSE;
    int cap = il->cap + (il->grow > 4 ? il->grow : 4);
    if (cap < n) cap = n;
    if (cap > MAX_IMAGES) cap = MAX_IMAGES;
    DWORD *p = cc_realloc(il->px, (size_t)cap * (size_t)il->cx * (size_t)il->cy * 4);
    if (p == NULL) return FALSE;
    il->px = p;
    il->cap = cap;
    return TRUE;
}

HIMAGELIST WINAPI ImageList_Create(int cx, int cy, UINT flags, int initial, int grow) {
    if (cx <= 0 || cy <= 0 || cx > 512 || cy > 512) return NULL;
    struct imagelist *il = cc_alloc(sizeof(*il));
    if (il == NULL) return NULL;
    il->magic = IL_MAGIC;
    il->cx = cx;
    il->cy = cy;
    il->flags = flags;
    il->grow = grow;
    il->bk = CLR_NONE;
    if (initial > 0 && !reserve(il, initial > 1024 ? 1024 : initial)) { cc_free(il); return NULL; }
    return (HIMAGELIST)il;
}

BOOL WINAPI ImageList_Destroy(HIMAGELIST h) {
    struct imagelist *il = IL(h);
    if (il == NULL) return FALSE;
    il->magic = 0;
    cc_free(il->px);
    cc_free(il);
    return TRUE;
}

int WINAPI ImageList_GetImageCount(HIMAGELIST h) { struct imagelist *il = IL(h); return il ? il->count : 0; }

BOOL WINAPI ImageList_SetImageCount(HIMAGELIST h, UINT n) {
    struct imagelist *il = IL(h);
    if (il == NULL || n > MAX_IMAGES || !reserve(il, (int)n)) return FALSE;
    for (int i = il->count; i < (int)n; i++) ZeroMemory(image(il, i), (size_t)il->cx * il->cy * 4);
    il->count = (int)n;
    return TRUE;
}

BOOL WINAPI ImageList_GetIconSize(HIMAGELIST h, int *cx, int *cy) {
    struct imagelist *il = IL(h);
    if (il == NULL || cx == NULL || cy == NULL) return FALSE;
    *cx = il->cx;
    *cy = il->cy;
    return TRUE;
}

BOOL WINAPI ImageList_SetIconSize(HIMAGELIST h, int cx, int cy) {
    struct imagelist *il = IL(h);
    if (il == NULL || cx <= 0 || cy <= 0 || cx > 512 || cy > 512) return FALSE;
    cc_free(il->px);
    il->px = NULL;
    il->cap = il->count = 0;
    il->cx = cx;
    il->cy = cy;
    return TRUE;
}

COLORREF WINAPI ImageList_SetBkColor(HIMAGELIST h, COLORREF c) {
    struct imagelist *il = IL(h);
    if (il == NULL) return CLR_NONE;
    COLORREF old = il->bk;
    il->bk = c;
    return old;
}

COLORREF WINAPI ImageList_GetBkColor(HIMAGELIST h) { struct imagelist *il = IL(h); return il ? il->bk : CLR_NONE; }

/* Los puntos de una imagen de GDI, de arriba hacia abajo, en ARGB (alfa tal
 * cual estaba). Se copian con BitBlt a una DIB propia. */
static DWORD *read_bitmap(HBITMAP bmp, int *w, int *h) {
    BITMAP bm;
    if (bmp == NULL || GetObjectW(bmp, sizeof(bm), &bm) < (int)sizeof(bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0
        || bm.bmWidth > 16384 || bm.bmHeight > 4096) return NULL;
    BITMAPINFO bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = bm.bmWidth;
    bi.bmiHeader.biHeight = -bm.bmHeight;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HBITMAP dib = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (dib == NULL || bits == NULL) return NULL;
    HDC sdc = CreateCompatibleDC(NULL), ddc = CreateCompatibleDC(NULL);
    HGDIOBJ so = SelectObject(sdc, bmp), dob = SelectObject(ddc, dib);
    BitBlt(ddc, 0, 0, bm.bmWidth, bm.bmHeight, sdc, 0, 0, SRCCOPY);
    SelectObject(sdc, so);
    SelectObject(ddc, dob);
    DeleteDC(sdc);
    DeleteDC(ddc);
    size_t n = (size_t)bm.bmWidth * (size_t)bm.bmHeight;
    DWORD *out = cc_alloc(n * 4);
    if (out != NULL) CopyMemory(out, bits, n * 4);
    DeleteObject(dib);
    *w = bm.bmWidth;
    *h = bm.bmHeight;
    return out;
}

/* Agrega las imágenes de una tira (ancho = n * cx). mask_color != CLR_NONE:
 * ese color es transparente. mask: imagen en blanco y negro (blanco =
 * transparente). Sin alfa propio, todo lo demás es opaco. */
static int add_strip(struct imagelist *il, HBITMAP bmp, HBITMAP mask, COLORREF mask_color) {
    int w, h;
    DWORD *src = read_bitmap(bmp, &w, &h);
    if (src == NULL) return -1;
    int mw = 0, mh = 0;
    DWORD *m = mask != NULL ? read_bitmap(mask, &mw, &mh) : NULL;
    int n = w / il->cx;
    if (n < 1) n = 1;
    int first = il->count;
    if (!reserve(il, il->count + n)) { cc_free(src); cc_free(m); return -1; }
    BOOL has_alpha = FALSE;
    if ((il->flags & ILC_COLOR32) == ILC_COLOR32) {
        for (size_t i = 0; i < (size_t)w * h && !has_alpha; i++) if (src[i] >> 24) has_alpha = TRUE;
    }
    DWORD key = mask_color == CLR_NONE ? 0xffffffffu
              : ((DWORD)GetRValue(mask_color) << 16) | ((DWORD)GetGValue(mask_color) << 8) | GetBValue(mask_color);
    for (int k = 0; k < n; k++) {
        DWORD *dst = image(il, first + k);
        for (int y = 0; y < il->cy; y++) {
            for (int x = 0; x < il->cx; x++) {
                int sx = k * il->cx + x;
                DWORD v = 0;
                if (sx < w && y < h) {
                    v = src[(size_t)y * w + sx];
                    if (!has_alpha) {
                        BOOL clear = (v & 0xffffff) == key;
                        if (m != NULL && sx < mw && y < mh && (m[(size_t)y * mw + sx] & 0xffffff) != 0) clear = TRUE;
                        v = clear ? 0 : (v | 0xff000000u);
                    }
                }
                dst[(size_t)y * il->cx + x] = v;
            }
        }
    }
    il->count += n;
    cc_free(src);
    cc_free(m);
    return first;
}

int WINAPI ImageList_Add(HIMAGELIST h, HBITMAP bmp, HBITMAP mask) {
    struct imagelist *il = IL(h);
    return il ? add_strip(il, bmp, mask, CLR_NONE) : -1;
}

int WINAPI ImageList_AddMasked(HIMAGELIST h, HBITMAP bmp, COLORREF mask) {
    struct imagelist *il = IL(h);
    return il ? add_strip(il, bmp, NULL, mask) : -1;
}

BOOL WINAPI ImageList_Replace(HIMAGELIST h, int i, HBITMAP bmp, HBITMAP mask) {
    struct imagelist *il = IL(h);
    if (il == NULL || i < 0 || i >= il->count) return FALSE;
    int saved = il->count;
    int at = add_strip(il, bmp, mask, CLR_NONE);
    if (at < 0) return FALSE;
    CopyMemory(image(il, i), image(il, at), (size_t)il->cx * il->cy * 4);
    il->count = saved;
    return TRUE;
}

/* MONE todavía no tiene íconos de verdad (LoadIcon da siempre el mismo):
 * un ícono se guarda como una hoja de papel genérica. */
static void generic_icon(DWORD *p, int cx, int cy) {
    for (int y = 0; y < cy; y++) {
        for (int x = 0; x < cx; x++) {
            int l = cx / 5, r = cx - cx / 5, t = cy / 10, b = cy - cy / 10;
            DWORD v = 0;
            if (x >= l && x < r && y >= t && y < b) {
                v = (x == l || x == r - 1 || y == t || y == b - 1) ? 0xff7a8699u : 0xfffbfcfeu;
            }
            p[(size_t)y * cx + x] = v;
        }
    }
}

int WINAPI ImageList_ReplaceIcon(HIMAGELIST h, int i, HICON icon) {
    (void)icon;
    struct imagelist *il = IL(h);
    if (il == NULL || i >= il->count) return -1;
    if (i < 0) {
        if (!reserve(il, il->count + 1)) return -1;
        i = il->count++;
    }
    generic_icon(image(il, i), il->cx, il->cy);
    return i;
}

BOOL WINAPI ImageList_Remove(HIMAGELIST h, int i) {
    struct imagelist *il = IL(h);
    if (il == NULL || i >= il->count) return FALSE;
    if (i < 0) { il->count = 0; return TRUE; }
    size_t one = (size_t)il->cx * il->cy;
    MoveMemory(image(il, i), image(il, i + 1), (size_t)(il->count - i - 1) * one * 4);
    il->count--;
    return TRUE;
}

BOOL WINAPI ImageList_GetImageInfo(HIMAGELIST h, int i, IMAGEINFO *info) {
    struct imagelist *il = IL(h);
    if (il == NULL || info == NULL || i < 0 || i >= il->count) return FALSE;
    ZeroMemory(info, sizeof(*info));
    SetRect(&info->rcImage, 0, 0, il->cx, il->cy);
    return TRUE;
}

HICON WINAPI ImageList_GetIcon(HIMAGELIST h, int i, UINT flags) {
    (void)flags;
    struct imagelist *il = IL(h);
    if (il == NULL || i < 0 || i >= il->count) return NULL;
    return LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
}

HIMAGELIST WINAPI ImageList_Duplicate(HIMAGELIST h) {
    struct imagelist *il = IL(h);
    if (il == NULL) return NULL;
    struct imagelist *c = (struct imagelist *)ImageList_Create(il->cx, il->cy, il->flags, il->count, il->grow);
    if (c == NULL) return NULL;
    if (il->count > 0 && !reserve(c, il->count)) { ImageList_Destroy((HIMAGELIST)c); return NULL; }
    if (il->count > 0) CopyMemory(c->px, il->px, (size_t)il->count * il->cx * il->cy * 4);
    c->count = il->count;
    c->bk = il->bk;
    return (HIMAGELIST)c;
}

BOOL WINAPI ImageList_DrawEx(HIMAGELIST h, int i, HDC dc, int x, int y, int dx, int dy, COLORREF bk, COLORREF fg,
                             UINT style) {
    (void)dx; (void)dy; (void)fg;
    struct imagelist *il = IL(h);
    if (il == NULL || i < 0 || i >= il->count || dc == NULL) return FALSE;
    if (bk == CLR_DEFAULT) bk = il->bk;
    if (bk != CLR_NONE && !(style & ILD_TRANSPARENT)) cc_fill(dc, x, y, x + il->cx, y + il->cy, bk);
    MoneDrawPixels(dc, x, y, il->cx, il->cy, image(il, i), il->cx, (style & (ILD_BLEND25 | ILD_BLEND50)) ? 1 : 0);
    return TRUE;
}

BOOL WINAPI ImageList_Draw(HIMAGELIST h, int i, HDC dc, int x, int y, UINT style) {
    return ImageList_DrawEx(h, i, dc, x, y, 0, 0, CLR_DEFAULT, CLR_DEFAULT, style);
}

BOOL WINAPI ImageList_DrawIndirect(IMAGELISTDRAWPARAMS *p) {
    if (p == NULL) return FALSE;
    return ImageList_DrawEx(p->himl, p->i, p->hdcDst, p->x, p->y, p->cx, p->cy, p->rgbBk, p->rgbFg, p->fStyle);
}

/* Desactivado: se dibuja en gris (lo usan las barras de herramientas). */
BOOL imagelist_draw_gray(HIMAGELIST h, int i, HDC dc, int x, int y) {
    struct imagelist *il = IL(h);
    if (il == NULL || i < 0 || i >= il->count) return FALSE;
    return MoneDrawPixels(dc, x, y, il->cx, il->cy, image(il, i), il->cx, 1);
}

/* ---- Imágenes propias (HINST_COMMCTRL) ----
 * Se dibujan con figuras simples en lugar de copiar las de Windows. */

static void put(DWORD *p, int cx, int cy, int x, int y, DWORD c) {
    if (x >= 0 && y >= 0 && x < cx && y < cy) p[(size_t)y * cx + x] = c;
}

static void box(DWORD *p, int cx, int cy, int l, int t, int r, int b, DWORD c) {
    for (int y = t; y < b; y++) for (int x = l; x < r; x++) put(p, cx, cy, x, y, c);
}

/* Una carpeta amarilla con una flecha hacia arriba (subir de carpeta). */
static void draw_parent(DWORD *p, int cx, int cy) {
    int s = cx < cy ? cx : cy;
    int u = s / 16 > 0 ? s / 16 : 1;
    box(p, cx, cy, 1 * u, 5 * u, 7 * u, 7 * u, 0xffe9b949u);
    box(p, cx, cy, 1 * u, 6 * u, 15 * u, 14 * u, 0xfff6cd5bu);
    /* Flecha. */
    for (int k = 0; k < 4 * u; k++) box(p, cx, cy, 8 * u - k, 3 * u + k, 8 * u + k + 1, 3 * u + k + 1, 0xff2f6fdcu);
    box(p, cx, cy, 7 * u, 7 * u, 9 * u + 1, 12 * u, 0xff2f6fdcu);
}

/* Una figura genérica para las demás (un cuadrado azul claro con borde). */
static void draw_generic(DWORD *p, int cx, int cy, int n) {
    int s = cx < cy ? cx : cy;
    int u = s / 16 > 0 ? s / 16 : 1;
    DWORD colors[] = { 0xff6aa1ffu, 0xff7cc47fu, 0xfff2a65au, 0xffb18cf0u };
    box(p, cx, cy, 3 * u, 3 * u, 13 * u, 13 * u, 0xff5b6676u);
    box(p, cx, cy, 4 * u, 4 * u, 12 * u, 12 * u, colors[n & 3]);
}

int imagelist_add_builtin(HIMAGELIST h, UINT_PTR which) {
    struct imagelist *il = IL(h);
    if (il == NULL) return -1;
    int n = 15; /* Las tiras estándar tienen 15 (STD) o 12 (VIEW) imágenes. */
    if (which == IDB_VIEW_SMALL_COLOR || which == IDB_VIEW_LARGE_COLOR) n = 12;
    else if (which == IDB_HIST_SMALL_COLOR || which == IDB_HIST_LARGE_COLOR) n = 5;
    if (!reserve(il, il->count + n)) return -1;
    int first = il->count;
    for (int k = 0; k < n; k++) {
        DWORD *p = image(il, first + k);
        ZeroMemory(p, (size_t)il->cx * il->cy * 4);
        BOOL view = which == IDB_VIEW_SMALL_COLOR || which == IDB_VIEW_LARGE_COLOR;
        if (view && k == VIEW_PARENTFOLDER) draw_parent(p, il->cx, il->cy);
        else draw_generic(p, il->cx, il->cy, k);
    }
    il->count += n;
    return first;
}
