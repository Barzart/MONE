/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* La lista con columnas (SysListView32) de la comctl32.dll de MONE: la que
 * usan los administradores de archivos para mostrar nombre, tamaño y fecha.
 * Se dibuja en la vista "detalles" (LVS_REPORT), con encabezado, íconos,
 * selección de varios elementos, barras de desplazamiento y teclado; las
 * otras vistas se muestran como una lista de una columna. El texto y el
 * ícono pueden venir del programa (LPSTR_TEXTCALLBACK, I_IMAGECALLBACK):
 * se piden con LVN_GETDISPINFO al dibujar. */
#include "comctl32_int.h"

BOOL imagelist_draw_gray(HIMAGELIST h, int i, HDC dc, int x, int y);

#define MAX_COLS   64
#define MAX_ROWS   (1 << 20)
#define SBAR       14       /* Ancho de las barras de desplazamiento. */
#define TEXT_MAX   1024

/* Colores de MONE. */
#define C_BG        RGB(0xff, 0xff, 0xff)
#define C_TEXT      RGB(0x1d, 0x23, 0x2c)
#define C_HEADER    RGB(0xf3, 0xf4, 0xf7)
#define C_HEADER_LN RGB(0xd5, 0xd9, 0xe0)
#define C_SEL       RGB(0x2f, 0x6f, 0xdc)
#define C_SEL_TEXT  RGB(0xff, 0xff, 0xff)
#define C_SEL_OFF   RGB(0xdc, 0xe4, 0xf2)
#define C_BORDER    RGB(0xc4, 0xca, 0xd3)
#define C_GRID      RGB(0xe8, 0xeb, 0xef)
#define C_TRACK     RGB(0xf1, 0xf2, 0xf5)
#define C_THUMB     RGB(0xb9, 0xc0, 0xcb)

struct col {
    WCHAR *text;
    int width, fmt, subitem, image;
};

struct row {
    WCHAR *text;           /* LPSTR_TEXTCALLBACKW: lo da el programa. */
    int image, indent;
    LPARAM lp;
    UINT state;
    WCHAR **sub;           /* Textos de las columnas 1..nsub. */
    int nsub;
};

enum drag { DRAG_NONE, DRAG_COLUMN, DRAG_VTHUMB, DRAG_HTHUMB, DRAG_HEADER };

struct lv {
    HWND h;
    struct col cols[MAX_COLS];
    int ncols;
    int order[MAX_COLS];
    struct row *rows;
    int nrows, cap;
    int top;               /* Primera fila visible. */
    int xoff;              /* Desplazamiento horizontal en puntos. */
    int focus, mark;       /* Elemento con el foco y ancla de Mayús. */
    DWORD exstyle;
    HIMAGELIST small, normal, state;
    COLORREF bk, text, textbk;
    HFONT font;
    BOOL has_focus;
    enum drag drag;
    int drag_col, drag_start, drag_value, drag_pressed;
    WCHAR search[64];
    int search_n;
    DWORD search_time;
    HWND header;           /* Ventana del encabezado (solo para LVM_GETHEADER). */
};

static struct lv *LV(HWND h) { return (struct lv *)GetWindowLongPtrW(h, 0); }
static DWORD style_of(struct lv *l) { return (DWORD)GetWindowLongW(l->h, GWL_STYLE); }
static BOOL report(struct lv *l) { return (style_of(l) & LVS_TYPEMASK) == LVS_REPORT; }

static int font_h(struct lv *l) { return MoneFontHeight(l->font); }

static int row_h(struct lv *l) {
    int h = font_h(l) + 4;
    int cx, cy;
    if (l->small != NULL && ImageList_GetIconSize(l->small, &cx, &cy) && cy + 2 > h) h = cy + 2;
    return h < 18 ? 18 : h;
}

static int header_h(struct lv *l) {
    if (!report(l) || (style_of(l) & LVS_NOCOLUMNHEADER)) return 0;
    return font_h(l) + 8;
}

static int border(struct lv *l) {
    return (GetWindowLongW(l->h, GWL_EXSTYLE) & WS_EX_CLIENTEDGE) || (style_of(l) & WS_BORDER) ? 1 : 0;
}

/* Las columnas que se ven: en "detalles", todas; si no, solo la primera. */
static int visible_cols(struct lv *l) { return report(l) ? l->ncols : (l->ncols > 0 ? 1 : 0); }

static int col_width(struct lv *l, int c) {
    if (!report(l)) {
        RECT r;
        GetClientRect(l->h, &r);
        return r.right - 2 * border(l) - SBAR;
    }
    return l->cols[c].width;
}

static int total_width(struct lv *l) {
    int w = 0;
    for (int i = 0; i < visible_cols(l); i++) w += col_width(l, l->order[i]);
    return w;
}

/* Áreas: la de las filas (sin encabezado ni barras) y si hay barras. */
struct layout {
    RECT client, list, header, vbar, hbar;
    BOOL has_v, has_h;
    int per_page;
};

static void layout(struct lv *l, struct layout *o) {
    GetClientRect(l->h, &o->client);
    int b = border(l);
    RECT in = { o->client.left + b, o->client.top + b, o->client.right - b, o->client.bottom - b };
    int hh = header_h(l), rh = row_h(l);
    int avail_h = in.bottom - in.top - hh;
    int avail_w = in.right - in.left;
    o->has_h = report(l) && total_width(l) > avail_w;
    if (o->has_h) avail_h -= SBAR;
    o->has_v = (long long)l->nrows * rh > avail_h;
    if (o->has_v) {
        avail_w -= SBAR;
        if (!o->has_h && report(l) && total_width(l) > avail_w) { o->has_h = TRUE; avail_h -= SBAR; }
    }
    SetRect(&o->header, in.left, in.top, in.left + avail_w, in.top + hh);
    SetRect(&o->list, in.left, in.top + hh, in.left + avail_w, in.top + hh + (avail_h > 0 ? avail_h : 0));
    SetRect(&o->vbar, in.left + avail_w, in.top, in.right, o->list.bottom);
    SetRect(&o->hbar, in.left, o->list.bottom, in.left + avail_w, in.bottom);
    o->per_page = avail_h > 0 ? avail_h / rh : 0;
    if (o->per_page < 1) o->per_page = 1;
}

static void clamp_scroll(struct lv *l) {
    struct layout o;
    layout(l, &o);
    int max_top = l->nrows - o.per_page;
    if (max_top < 0) max_top = 0;
    if (l->top > max_top) l->top = max_top;
    if (l->top < 0) l->top = 0;
    int max_x = total_width(l) - (o.list.right - o.list.left);
    if (max_x < 0) max_x = 0;
    if (l->xoff > max_x) l->xoff = max_x;
    if (l->xoff < 0) l->xoff = 0;
}

static void redraw(struct lv *l) { InvalidateRect(l->h, NULL, TRUE); }

/* ---- Notificaciones ---- */

static LRESULT notify_lv(struct lv *l, UINT code, int item, int sub, UINT newst, UINT oldst, UINT changed, POINT pt) {
    NMLISTVIEW nm;
    ZeroMemory(&nm, sizeof(nm));
    nm.iItem = item;
    nm.iSubItem = sub;
    nm.uNewState = newst;
    nm.uOldState = oldst;
    nm.uChanged = changed;
    nm.ptAction = pt;
    if (item >= 0 && item < l->nrows) nm.lParam = l->rows[item].lp;
    return cc_notify(l->h, code, &nm.hdr);
}

static LRESULT notify_activate(struct lv *l, UINT code, int item, int sub, POINT pt) {
    NMITEMACTIVATE nm;
    ZeroMemory(&nm, sizeof(nm));
    nm.iItem = item;
    nm.iSubItem = sub;
    nm.ptAction = pt;
    if (item >= 0 && item < l->nrows) nm.lParam = l->rows[item].lp;
    UINT k = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000) k |= LVKF_SHIFT;
    if (GetKeyState(VK_CONTROL) & 0x8000) k |= LVKF_CONTROL;
    if (GetKeyState(VK_MENU) & 0x8000) k |= LVKF_ALT;
    nm.uKeyFlags = k;
    return cc_notify(l->h, code, &nm.hdr);
}

/* ---- Textos e íconos (propios o pedidos al programa) ---- */

static LPCWSTR item_text(struct lv *l, int i, int sub, WCHAR *buf) {
    struct row *r = &l->rows[i];
    LPCWSTR t;
    /* Una columna sin texto puesto se le pide al programa (como en Windows). */
    if (sub == 0) t = r->text;
    else t = sub <= r->nsub && r->sub[sub - 1] != NULL ? r->sub[sub - 1] : LPSTR_TEXTCALLBACKW;
    if (t != LPSTR_TEXTCALLBACKW) return t != NULL ? t : L"";
    NMLVDISPINFOW di;
    ZeroMemory(&di, sizeof(di));
    buf[0] = 0;
    di.item.mask = LVIF_TEXT;
    di.item.iItem = i;
    di.item.iSubItem = sub;
    di.item.pszText = buf;
    di.item.cchTextMax = TEXT_MAX;
    di.item.lParam = r->lp;
    cc_notify(l->h, LVN_GETDISPINFOW, &di.hdr);
    if (di.item.pszText == NULL) return L"";
    if (di.item.pszText != buf) {
        lstrcpynW(buf, di.item.pszText, TEXT_MAX);
    }
    buf[TEXT_MAX - 1] = 0;
    return buf;
}

static int item_image(struct lv *l, int i) {
    struct row *r = &l->rows[i];
    if (r->image != I_IMAGECALLBACK) return r->image;
    NMLVDISPINFOW di;
    ZeroMemory(&di, sizeof(di));
    di.item.mask = LVIF_IMAGE;
    di.item.iItem = i;
    di.item.iImage = -1;
    di.item.lParam = r->lp;
    cc_notify(l->h, LVN_GETDISPINFOW, &di.hdr);
    return di.item.iImage;
}

/* ---- Filas ---- */

static void free_row(struct row *r) {
    if (r->text != LPSTR_TEXTCALLBACKW) cc_free(r->text);
    for (int k = 0; k < r->nsub; k++) if (r->sub[k] != LPSTR_TEXTCALLBACKW) cc_free(r->sub[k]);
    cc_free(r->sub);
    ZeroMemory(r, sizeof(*r));
}

static WCHAR *keep_text(LPCWSTR t) {
    if (t == LPSTR_TEXTCALLBACKW) return LPSTR_TEXTCALLBACKW;
    return cc_dup(t != NULL ? t : L"");
}

static void set_cell_text(struct row *r, int sub, LPCWSTR t) {
    if (sub == 0) {
        if (r->text != LPSTR_TEXTCALLBACKW) cc_free(r->text);
        r->text = keep_text(t);
        return;
    }
    if (sub < 0 || sub > MAX_COLS) return;
    if (sub > r->nsub) {
        WCHAR **n = cc_realloc(r->sub, (size_t)sub * sizeof(WCHAR *));
        if (n == NULL) return;
        for (int k = r->nsub; k < sub; k++) n[k] = NULL;
        r->sub = n;
        r->nsub = sub;
    }
    if (r->sub[sub - 1] != LPSTR_TEXTCALLBACKW) cc_free(r->sub[sub - 1]);
    r->sub[sub - 1] = keep_text(t);
}

static void change_state(struct lv *l, int i, UINT state, UINT mask) {
    if (i < 0 || i >= l->nrows) return;
    struct row *r = &l->rows[i];
    UINT old = r->state;
    UINT nw = (old & ~mask) | (state & mask);
    if (nw == old) return;
    if ((mask & LVIS_SELECTED) && (style_of(l) & LVS_SINGLESEL) && (nw & LVIS_SELECTED)) {
        for (int k = 0; k < l->nrows; k++) {
            if (k != i && (l->rows[k].state & LVIS_SELECTED)) {
                UINT o2 = l->rows[k].state;
                l->rows[k].state &= ~LVIS_SELECTED;
                notify_lv(l, LVN_ITEMCHANGED, k, 0, l->rows[k].state, o2, LVIF_STATE, (POINT){ 0, 0 });
            }
        }
    }
    if ((mask & LVIS_FOCUSED) && (nw & LVIS_FOCUSED)) {
        if (l->focus >= 0 && l->focus < l->nrows && l->focus != i) {
            UINT o2 = l->rows[l->focus].state;
            l->rows[l->focus].state &= ~LVIS_FOCUSED;
            notify_lv(l, LVN_ITEMCHANGED, l->focus, 0, l->rows[l->focus].state, o2, LVIF_STATE, (POINT){ 0, 0 });
        }
        l->focus = i;
    } else if ((mask & LVIS_FOCUSED) && l->focus == i) {
        l->focus = -1;
    }
    r = &l->rows[i];
    r->state = nw;
    notify_lv(l, LVN_ITEMCHANGED, i, 0, nw, old, LVIF_STATE, (POINT){ 0, 0 });
}

static void select_only(struct lv *l, int i) {
    for (int k = 0; k < l->nrows; k++) if (k != i && (l->rows[k].state & LVIS_SELECTED)) change_state(l, k, 0, LVIS_SELECTED);
    if (i >= 0) change_state(l, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
}

static void select_range(struct lv *l, int a, int b) {
    if (a > b) { int t = a; a = b; b = t; }
    for (int k = 0; k < l->nrows; k++) {
        BOOL in = k >= a && k <= b;
        if (in != ((l->rows[k].state & LVIS_SELECTED) != 0)) change_state(l, k, in ? LVIS_SELECTED : 0, LVIS_SELECTED);
    }
}

static void ensure_visible(struct lv *l, int i) {
    struct layout o;
    layout(l, &o);
    if (i < l->top) l->top = i;
    else if (i >= l->top + o.per_page) l->top = i - o.per_page + 1;
    clamp_scroll(l);
}

static int insert_row(struct lv *l, const LVITEMW *it) {
    if (it->iSubItem != 0 || l->nrows >= MAX_ROWS) return -1;
    if (l->nrows >= l->cap) {
        int cap = l->cap < 64 ? 64 : l->cap * 2;
        struct row *n = cc_realloc(l->rows, (size_t)cap * sizeof(struct row));
        if (n == NULL) return -1;
        l->rows = n;
        l->cap = cap;
    }
    int at = it->iItem;
    if (at < 0 || at > l->nrows) at = l->nrows;
    MoveMemory(&l->rows[at + 1], &l->rows[at], (size_t)(l->nrows - at) * sizeof(struct row));
    struct row *r = &l->rows[at];
    ZeroMemory(r, sizeof(*r));
    r->text = (it->mask & LVIF_TEXT) ? keep_text(it->pszText) : cc_dup(L"");
    r->image = (it->mask & LVIF_IMAGE) ? it->iImage : 0;
    r->lp = (it->mask & LVIF_PARAM) ? it->lParam : 0;
    r->indent = (it->mask & LVIF_INDENT) ? it->iIndent : 0;
    r->state = (it->mask & LVIF_STATE) ? (it->state & it->stateMask) : 0;
    l->nrows++;
    if (l->focus >= at) l->focus++;
    if (l->mark >= at) l->mark++;
    if (r->state & LVIS_FOCUSED) l->focus = at;
    notify_lv(l, LVN_INSERTITEM, at, 0, 0, 0, 0, (POINT){ 0, 0 });
    redraw(l);
    return at;
}

static BOOL set_item(struct lv *l, const LVITEMW *it) {
    if (it->iItem < 0 || it->iItem >= l->nrows) return FALSE;
    struct row *r = &l->rows[it->iItem];
    if (it->mask & LVIF_TEXT) set_cell_text(r, it->iSubItem, it->pszText);
    if (it->iSubItem == 0) {
        if (it->mask & LVIF_IMAGE) r->image = it->iImage;
        if (it->mask & LVIF_PARAM) r->lp = it->lParam;
        if (it->mask & LVIF_INDENT) r->indent = it->iIndent;
        if (it->mask & LVIF_STATE) change_state(l, it->iItem, it->state, it->stateMask);
    }
    redraw(l);
    return TRUE;
}

static BOOL get_item(struct lv *l, LVITEMW *it) {
    if (it->iItem < 0 || it->iItem >= l->nrows) return FALSE;
    struct row *r = &l->rows[it->iItem];
    if (it->mask & LVIF_TEXT) {
        WCHAR buf[TEXT_MAX];
        LPCWSTR t = item_text(l, it->iItem, it->iSubItem, buf);
        if (it->pszText != NULL && it->cchTextMax > 0) lstrcpynW(it->pszText, t, it->cchTextMax);
    }
    if (it->mask & LVIF_IMAGE) it->iImage = it->iSubItem == 0 ? item_image(l, it->iItem) : -1;
    if (it->mask & LVIF_PARAM) it->lParam = r->lp;
    if (it->mask & LVIF_INDENT) it->iIndent = r->indent;
    if (it->mask & LVIF_STATE) it->state = r->state & it->stateMask;
    return TRUE;
}

static BOOL delete_row(struct lv *l, int i) {
    if (i < 0 || i >= l->nrows) return FALSE;
    notify_lv(l, LVN_DELETEITEM, i, 0, 0, 0, 0, (POINT){ 0, 0 });
    if (i >= l->nrows) return FALSE;
    free_row(&l->rows[i]);
    MoveMemory(&l->rows[i], &l->rows[i + 1], (size_t)(l->nrows - i - 1) * sizeof(struct row));
    l->nrows--;
    if (l->focus == i) l->focus = -1; else if (l->focus > i) l->focus--;
    if (l->mark == i) l->mark = -1; else if (l->mark > i) l->mark--;
    clamp_scroll(l);
    redraw(l);
    return TRUE;
}

static void delete_all(struct lv *l) {
    if (l->nrows > 0) notify_lv(l, LVN_DELETEALLITEMS, -1, 0, 0, 0, 0, (POINT){ 0, 0 });
    for (int i = 0; i < l->nrows; i++) free_row(&l->rows[i]);
    l->nrows = 0;
    l->focus = l->mark = -1;
    l->top = 0;
    redraw(l);
}

/* Ordena con la función del programa (por lParam o por índice). Inserción
 * estable: las listas de archivos son de miles, no de millones. */
static void sort_rows(struct lv *l, PFNLVCOMPARE cmp, LPARAM data, BOOL by_index) {
    if (cmp == NULL || l->nrows < 2) return;
    /* Por índice: se compara con los lugares de antes de empezar. */
    int *idx = by_index ? cc_alloc((size_t)l->nrows * sizeof(int)) : NULL;
    if (by_index && idx == NULL) return;
    if (idx != NULL) for (int i = 0; i < l->nrows; i++) idx[i] = i;
    struct row *orig = NULL;
    if (by_index) {
        orig = cc_alloc((size_t)l->nrows * sizeof(struct row));
        if (orig == NULL) { cc_free(idx); return; }
        CopyMemory(orig, l->rows, (size_t)l->nrows * sizeof(struct row));
    }
    /* Ordenar por mezcla (estable, n log n) sobre un arreglo de índices. */
    int n = l->nrows;
    int *a = cc_alloc((size_t)n * sizeof(int)), *tmp = cc_alloc((size_t)n * sizeof(int));
    if (a == NULL || tmp == NULL) { cc_free(a); cc_free(tmp); cc_free(idx); cc_free(orig); return; }
    for (int i = 0; i < n; i++) a[i] = i;
    struct row *src = by_index ? orig : l->rows;
    for (int width = 1; width < n; width *= 2) {
        for (int lo = 0; lo < n; lo += 2 * width) {
            int mid = lo + width < n ? lo + width : n, hi = lo + 2 * width < n ? lo + 2 * width : n;
            int i = lo, j = mid, k = lo;
            while (i < mid && j < hi) {
                int c = by_index ? cmp((LPARAM)a[i], (LPARAM)a[j], data) : cmp(src[a[i]].lp, src[a[j]].lp, data);
                tmp[k++] = c <= 0 ? a[i++] : a[j++];
            }
            while (i < mid) tmp[k++] = a[i++];
            while (j < hi) tmp[k++] = a[j++];
        }
        int *t = a; a = tmp; tmp = t;
    }
    struct row *sorted = cc_alloc((size_t)n * sizeof(struct row));
    if (sorted != NULL) {
        int new_focus = -1, new_mark = -1;
        for (int i = 0; i < n; i++) {
            sorted[i] = src[a[i]];
            if (a[i] == l->focus) new_focus = i;
            if (a[i] == l->mark) new_mark = i;
        }
        CopyMemory(l->rows, sorted, (size_t)n * sizeof(struct row));
        l->focus = new_focus;
        l->mark = new_mark;
        cc_free(sorted);
    }
    cc_free(a); cc_free(tmp); cc_free(idx); cc_free(orig);
    redraw(l);
}

/* ---- Columnas ---- */

static int insert_col(struct lv *l, int at, const LVCOLUMNW *c) {
    if (l->ncols >= MAX_COLS || c == NULL) return -1;
    if (at < 0 || at > l->ncols) at = l->ncols;
    MoveMemory(&l->cols[at + 1], &l->cols[at], (size_t)(l->ncols - at) * sizeof(struct col));
    struct col *k = &l->cols[at];
    ZeroMemory(k, sizeof(*k));
    k->text = cc_dup((c->mask & LVCF_TEXT) && c->pszText != NULL ? c->pszText : L"");
    k->width = (c->mask & LVCF_WIDTH) ? c->cx : 100;
    k->fmt = (c->mask & LVCF_FMT) ? c->fmt : LVCFMT_LEFT;
    k->subitem = (c->mask & LVCF_SUBITEM) ? c->iSubItem : at;
    k->image = (c->mask & LVCF_IMAGE) ? c->iImage : -1;
    /* El orden de dibujo: la nueva va en su lugar; las demás se corren. */
    for (int i = 0; i < l->ncols; i++) if (l->order[i] >= at) l->order[i]++;
    MoveMemory(&l->order[at + 1], &l->order[at], (size_t)(l->ncols - at) * sizeof(int));
    l->order[at] = at;
    l->ncols++;
    redraw(l);
    return at;
}

static BOOL delete_col(struct lv *l, int at) {
    if (at < 0 || at >= l->ncols) return FALSE;
    cc_free(l->cols[at].text);
    MoveMemory(&l->cols[at], &l->cols[at + 1], (size_t)(l->ncols - at - 1) * sizeof(struct col));
    int j = 0;
    for (int i = 0; i < l->ncols; i++) {
        if (l->order[i] == at) continue;
        l->order[j++] = l->order[i] > at ? l->order[i] - 1 : l->order[i];
    }
    l->ncols--;
    redraw(l);
    return TRUE;
}

static BOOL set_col(struct lv *l, int at, const LVCOLUMNW *c) {
    if (at < 0 || at >= l->ncols || c == NULL) return FALSE;
    struct col *k = &l->cols[at];
    if (c->mask & LVCF_TEXT) { cc_free(k->text); k->text = cc_dup(c->pszText != NULL ? c->pszText : L""); }
    if (c->mask & LVCF_WIDTH) k->width = c->cx;
    if (c->mask & LVCF_FMT) k->fmt = c->fmt;
    if (c->mask & LVCF_SUBITEM) k->subitem = c->iSubItem;
    if (c->mask & LVCF_IMAGE) k->image = c->iImage;
    redraw(l);
    return TRUE;
}

static BOOL get_col(struct lv *l, int at, LVCOLUMNW *c) {
    if (at < 0 || at >= l->ncols || c == NULL) return FALSE;
    struct col *k = &l->cols[at];
    if ((c->mask & LVCF_TEXT) && c->pszText != NULL && c->cchTextMax > 0) lstrcpynW(c->pszText, k->text, c->cchTextMax);
    if (c->mask & LVCF_WIDTH) c->cx = k->width;
    if (c->mask & LVCF_FMT) c->fmt = k->fmt;
    if (c->mask & LVCF_SUBITEM) c->iSubItem = k->subitem;
    if (c->mask & LVCF_IMAGE) c->iImage = k->image;
    if (c->mask & LVCF_ORDER) {
        for (int i = 0; i < l->ncols; i++) if (l->order[i] == at) c->iOrder = i;
    }
    return TRUE;
}

static int text_width(struct lv *l, LPCWSTR s) { return MoneTextWidth(l->font, s, -1); }

static BOOL set_col_width(struct lv *l, int at, int w) {
    if (at < 0 || at >= l->ncols) return FALSE;
    if (w == LVSCW_AUTOSIZE || w == LVSCW_AUTOSIZE_USEHEADER) {
        int best = w == LVSCW_AUTOSIZE_USEHEADER ? text_width(l, l->cols[at].text) + 16 : 20;
        WCHAR buf[TEXT_MAX];
        int extra = at == 0 && l->small != NULL ? 22 : 0;
        for (int i = 0; i < l->nrows && i < 5000; i++) {
            int tw = text_width(l, item_text(l, i, l->cols[at].subitem, buf)) + 12 + extra;
            if (tw > best) best = tw;
        }
        w = best;
    }
    if (w < 0) w = 0;
    l->cols[at].width = w;
    redraw(l);
    return TRUE;
}

/* ---- Posiciones ---- */

/* Izquierda de la columna c (en coordenadas de la ventana) y su ancho. */
static int col_left(struct lv *l, const struct layout *o, int c) {
    int x = o->list.left - l->xoff;
    for (int i = 0; i < visible_cols(l); i++) {
        if (l->order[i] == c) return x;
        x += col_width(l, l->order[i]);
    }
    return x;
}

static void item_rect(struct lv *l, const struct layout *o, int i, int code, RECT *r) {
    int rh = row_h(l);
    int y = o->list.top + (i - l->top) * rh;
    int x0 = col_left(l, o, 0);
    int w0 = l->ncols > 0 ? col_width(l, 0) : o->list.right - o->list.left;
    int icon = l->small != NULL ? 20 : 0;
    switch (code) {
    case LVIR_ICON: SetRect(r, x0 + 2, y, x0 + 2 + (icon ? 16 : 0), y + rh); break;
    case LVIR_LABEL: SetRect(r, x0 + 2 + icon, y, x0 + w0, y + rh); break;
    case LVIR_SELECTBOUNDS:
    case LVIR_BOUNDS:
    default: {
        int right = o->list.left - l->xoff + (report(l) ? total_width(l) : w0);
        SetRect(r, o->list.left - l->xoff, y, right, y + rh);
        break;
    }
    }
}

/* Fila y columna bajo (x, y); -1 si no hay. */
static int hit_row(struct lv *l, const struct layout *o, int x, int y, int *sub, UINT *flags) {
    POINT p = { x, y };
    if (sub) *sub = -1;
    if (flags) *flags = LVHT_NOWHERE;
    if (!PtInRect(&o->list, p)) return -1;
    int i = l->top + (y - o->list.top) / row_h(l);
    if (i < 0 || i >= l->nrows) return -1;
    int xx = o->list.left - l->xoff;
    int found = -1;
    for (int k = 0; k < visible_cols(l); k++) {
        int c = l->order[k], w = col_width(l, c);
        if (x >= xx && x < xx + w) { found = c; break; }
        xx += w;
    }
    if (found < 0 && report(l)) {
        if (flags) *flags = LVHT_ONITEM; /* Más allá de la última columna: igual cuenta la fila. */
        if (sub) *sub = 0;
        return i;
    }
    if (sub) *sub = found < 0 ? 0 : found;
    if (flags) {
        RECT ir;
        item_rect(l, o, i, LVIR_ICON, &ir);
        *flags = (found == 0 && x < ir.right) ? LVHT_ONITEMICON : LVHT_ONITEMLABEL;
    }
    return i;
}

/* ---- Dibujar ---- */

static void draw_header(struct lv *l, HDC dc, const struct layout *o) {
    if (o->header.bottom <= o->header.top) return;
    cc_fill(dc, o->header.left, o->header.top, o->header.right, o->header.bottom, C_HEADER);
    cc_fill(dc, o->header.left, o->header.bottom - 1, o->header.right, o->header.bottom, C_HEADER_LN);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(0x4a, 0x52, 0x5e));
    int x = o->header.left - l->xoff;
    for (int k = 0; k < l->ncols; k++) {
        int c = l->order[k];
        int w = l->cols[c].width;
        RECT cell = { x, o->header.top, x + w, o->header.bottom - 1 };
        if (cell.right > o->header.left && cell.left < o->header.right) {
            if (l->drag == DRAG_HEADER && l->drag_col == c && l->drag_pressed) {
                cc_fill(dc, cell.left, cell.top, cell.right, cell.bottom, RGB(0xe2, 0xe6, 0xec));
            }
            cc_fill(dc, cell.right - 1, cell.top + 4, cell.right, cell.bottom - 4, C_HEADER_LN);
            RECT tr = { cell.left + 6, cell.top, cell.right - 6, cell.bottom };
            if (tr.right > o->header.right) tr.right = o->header.right;
            UINT align = (l->cols[c].fmt & LVCFMT_JUSTIFYMASK) == LVCFMT_RIGHT ? DT_RIGHT
                       : (l->cols[c].fmt & LVCFMT_JUSTIFYMASK) == LVCFMT_CENTER ? DT_CENTER : DT_LEFT;
            DrawTextW(dc, l->cols[c].text, -1, &tr, align | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        }
        x += w;
    }
}

static void draw_bar(HDC dc, const RECT *r, BOOL vertical, int pos, int page, int total) {
    cc_fill(dc, r->left, r->top, r->right, r->bottom, C_TRACK);
    if (total <= page || total <= 0) return;
    int len = vertical ? r->bottom - r->top : r->right - r->left;
    int tl = (int)((long long)len * page / total);
    if (tl < 20) tl = 20;
    if (tl > len) tl = len;
    int tp = (int)((long long)(len - tl) * pos / (total - page));
    if (vertical) cc_fill(dc, r->left + 3, r->top + tp + 2, r->right - 3, r->top + tp + tl - 2, C_THUMB);
    else cc_fill(dc, r->left + tp + 2, r->top + 3, r->left + tp + tl - 2, r->bottom - 3, C_THUMB);
}

static LRESULT custom_draw(struct lv *l, HDC dc, DWORD stage, int item, int sub, const RECT *rc, COLORREF *text, COLORREF *bk) {
    NMLVCUSTOMDRAW cd;
    ZeroMemory(&cd, sizeof(cd));
    cd.nmcd.dwDrawStage = stage;
    cd.nmcd.hdc = dc;
    if (rc != NULL) cd.nmcd.rc = *rc;
    cd.nmcd.dwItemSpec = (DWORD_PTR)(item < 0 ? 0 : item);
    if (item >= 0 && item < l->nrows) {
        cd.nmcd.lItemlParam = l->rows[item].lp;
        if (l->rows[item].state & LVIS_SELECTED) cd.nmcd.uItemState |= CDIS_SELECTED;
        if (l->rows[item].state & LVIS_FOCUSED) cd.nmcd.uItemState |= CDIS_FOCUS;
    }
    cd.iSubItem = sub;
    cd.clrText = text ? *text : C_TEXT;
    cd.clrTextBk = bk ? *bk : C_BG;
    LRESULT r = cc_notify(l->h, NM_CUSTOMDRAW, &cd.nmcd.hdr);
    if (text) *text = cd.clrText;
    if (bk) *bk = cd.clrTextBk;
    return r;
}

static void paint(struct lv *l) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(l->h, &ps);
    if (dc == NULL) { EndPaint(l->h, &ps); return; }
    clamp_scroll(l);
    struct layout o;
    layout(l, &o);
    COLORREF bg = l->bk == CLR_NONE ? C_BG : l->bk;
    cc_fill(dc, o.client.left, o.client.top, o.client.right, o.client.bottom, bg);
    if (l->font) SelectObject(dc, l->font);
    LRESULT cdm = custom_draw(l, dc, CDDS_PREPAINT, -1, 0, &o.client, NULL, NULL);
    int rh = row_h(l);
    WCHAR buf[TEXT_MAX];
    SetBkMode(dc, TRANSPARENT);
    BOOL grid = (l->exstyle & LVS_EX_GRIDLINES) && report(l);
    for (int i = l->top; i < l->nrows && i < l->top + o.per_page + 1; i++) {
        RECT rr;
        item_rect(l, &o, i, LVIR_BOUNDS, &rr);
        if (rr.top >= o.list.bottom) break;
        struct row *r = &l->rows[i];
        BOOL sel = (r->state & LVIS_SELECTED) != 0;
        BOOL show_sel = sel && (l->has_focus || (style_of(l) & LVS_SHOWSELALWAYS) || TRUE);
        COLORREF tc = l->text != CLR_DEFAULT ? l->text : C_TEXT, bc = bg;
        if (show_sel) {
            bc = l->has_focus ? C_SEL : C_SEL_OFF;
            tc = l->has_focus ? C_SEL_TEXT : C_TEXT;
        }
        if (cdm & CDRF_NOTIFYITEMDRAW) {
            COLORREF t2 = tc, b2 = bc;
            custom_draw(l, dc, CDDS_ITEMPREPAINT, i, 0, &rr, &t2, &b2);
            if (!show_sel) { tc = t2; if (b2 != CLR_DEFAULT && b2 != C_BG) bc = b2; }
        }
        RECT band = { rr.left, rr.top, rr.right, rr.bottom };
        if (band.right < o.list.right && report(l) && (l->exstyle & LVS_EX_FULLROWSELECT) == 0) {
            /* Sin selección de fila completa, se marca hasta el final del texto. */
        }
        if (band.bottom > o.list.bottom) band.bottom = o.list.bottom;
        if (band.right > o.list.right) band.right = o.list.right;
        if (band.left < o.list.left) band.left = o.list.left;
        if (bc != bg) cc_fill(dc, band.left, band.top, band.right, band.bottom, bc);
        if (i == l->focus && l->has_focus && !sel) {
            cc_fill(dc, band.left, band.top, band.right, band.top + 1, C_SEL);
            cc_fill(dc, band.left, band.bottom - 1, band.right, band.bottom, C_SEL);
        }
        if (r->state & LVIS_CUT) tc = RGB(0x90, 0x98, 0xa4);
        SetTextColor(dc, tc);
        int x = o.list.left - l->xoff;
        for (int k = 0; k < visible_cols(l) || (k == 0 && l->ncols == 0); k++) {
            int c = l->ncols > 0 ? l->order[k] : 0;
            int w = l->ncols > 0 ? col_width(l, c) : o.list.right - o.list.left;
            RECT cell = { x, rr.top, x + w, rr.bottom };
            x += w;
            if (cell.right <= o.list.left || cell.left >= o.list.right) continue;
            RECT clip = cell;
            if (clip.left < o.list.left) clip.left = o.list.left;
            if (clip.right > o.list.right) clip.right = o.list.right;
            if (clip.bottom > o.list.bottom) clip.bottom = o.list.bottom;
            int tx = cell.left + 6;
            int sub = l->ncols > 0 ? l->cols[c].subitem : 0;
            if (sub == 0) {
                tx = cell.left + 4 + r->indent * 16;
                HIMAGELIST il = report(l) || (style_of(l) & LVS_TYPEMASK) != LVS_ICON ? l->small : l->normal;
                if (il == NULL) il = l->small;
                if (il != NULL) {
                    int img = item_image(l, i);
                    int cx = 16, cy = 16;
                    ImageList_GetIconSize(il, &cx, &cy);
                    if (img >= 0 && cell.left + 2 + cx <= clip.right + cx) {
                        if (r->state & LVIS_CUT) imagelist_draw_gray(il, img, dc, tx, cell.top + (rh - cy) / 2);
                        else ImageList_Draw(il, img, dc, tx, cell.top + (rh - cy) / 2, ILD_TRANSPARENT);
                    }
                    tx += cx + 4;
                }
            }
            LPCWSTR t = item_text(l, i, sub, buf);
            RECT tr = { tx, cell.top, cell.right - 6, cell.bottom };
            UINT align = DT_LEFT;
            if (l->ncols > 0 && sub != 0) {
                int f = l->cols[c].fmt & LVCFMT_JUSTIFYMASK;
                if (f == LVCFMT_RIGHT) align = DT_RIGHT; else if (f == LVCFMT_CENTER) align = DT_CENTER;
            }
            if (tr.right > clip.right) tr.right = clip.right;
            if (tr.left < tr.right) DrawTextW(dc, t, -1, &tr, align | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
            if (grid) cc_fill(dc, cell.right - 1, cell.top, cell.right, cell.bottom, C_GRID);
        }
        if (grid) cc_fill(dc, band.left, band.bottom - 1, band.right, band.bottom, C_GRID);
    }
    /* Lo que quedó a la derecha de las columnas o abajo de la última fila
     * ya tiene el color de fondo. */
    draw_header(l, dc, &o);
    if (o.has_v) draw_bar(dc, &o.vbar, TRUE, l->top, o.per_page, l->nrows);
    if (o.has_h) draw_bar(dc, &o.hbar, FALSE, l->xoff, o.list.right - o.list.left, total_width(l));
    if (o.has_v && o.has_h) cc_fill(dc, o.vbar.left, o.hbar.top, o.vbar.right, o.hbar.bottom, C_TRACK);
    int b = border(l);
    if (b) {
        COLORREF bcol = l->has_focus ? RGB(0x8d, 0xa9, 0xdc) : C_BORDER;
        cc_fill(dc, o.client.left, o.client.top, o.client.right, o.client.top + 1, bcol);
        cc_fill(dc, o.client.left, o.client.bottom - 1, o.client.right, o.client.bottom, bcol);
        cc_fill(dc, o.client.left, o.client.top, o.client.left + 1, o.client.bottom, bcol);
        cc_fill(dc, o.client.right - 1, o.client.top, o.client.right, o.client.bottom, bcol);
    }
    if (cdm & CDRF_NOTIFYPOSTPAINT) custom_draw(l, dc, CDDS_POSTPAINT, -1, 0, &o.client, NULL, NULL);
    EndPaint(l->h, &ps);
}

/* ---- Mouse ---- */

static int header_edge(struct lv *l, const struct layout *o, int x) {
    int xx = o->header.left - l->xoff;
    for (int k = 0; k < l->ncols; k++) {
        int c = l->order[k];
        xx += l->cols[c].width;
        if (x >= xx - 4 && x <= xx + 3) return c;
    }
    return -1;
}

static int header_col(struct lv *l, const struct layout *o, int x) {
    int xx = o->header.left - l->xoff;
    for (int k = 0; k < l->ncols; k++) {
        int c = l->order[k];
        if (x >= xx && x < xx + l->cols[c].width) return c;
        xx += l->cols[c].width;
    }
    return -1;
}

static void scroll_to(struct lv *l, int top) {
    l->top = top;
    clamp_scroll(l);
    redraw(l);
}

static void bar_click(struct lv *l, const struct layout *o, BOOL vertical, int at) {
    if (vertical) {
        int len = o->vbar.bottom - o->vbar.top, total = l->nrows, page = o->per_page;
        int tl = (int)((long long)len * page / (total > 0 ? total : 1));
        if (tl < 20) tl = 20;
        int tp = total > page ? (int)((long long)(len - tl) * l->top / (total - page)) : 0;
        int y = at - o->vbar.top;
        if (y < tp) scroll_to(l, l->top - page);
        else if (y >= tp + tl) scroll_to(l, l->top + page);
        else { l->drag = DRAG_VTHUMB; l->drag_start = at; l->drag_value = l->top; SetCapture(l->h); }
    } else {
        int len = o->hbar.right - o->hbar.left, total = total_width(l), page = o->list.right - o->list.left;
        int tl = (int)((long long)len * page / (total > 0 ? total : 1));
        if (tl < 20) tl = 20;
        int tp = total > page ? (int)((long long)(len - tl) * l->xoff / (total - page)) : 0;
        int x = at - o->hbar.left;
        if (x < tp) l->xoff -= page;
        else if (x >= tp + tl) l->xoff += page;
        else { l->drag = DRAG_HTHUMB; l->drag_start = at; l->drag_value = l->xoff; SetCapture(l->h); }
        clamp_scroll(l);
        redraw(l);
    }
}

static void mouse_down(struct lv *l, int x, int y, BOOL right, BOOL dbl) {
    if (GetFocus() != l->h) SetFocus(l->h);
    struct layout o;
    layout(l, &o);
    POINT p = { x, y };
    if (!right && o.has_v && PtInRect(&o.vbar, p)) { bar_click(l, &o, TRUE, y); return; }
    if (!right && o.has_h && PtInRect(&o.hbar, p)) { bar_click(l, &o, FALSE, x); return; }
    if (PtInRect(&o.header, p)) {
        if (right) return;
        int edge = header_edge(l, &o, x);
        if (edge >= 0) {
            l->drag = DRAG_COLUMN;
            l->drag_col = edge;
            l->drag_start = x;
            l->drag_value = l->cols[edge].width;
        } else {
            l->drag = DRAG_HEADER;
            l->drag_col = header_col(l, &o, x);
            l->drag_pressed = TRUE;
            redraw(l);
        }
        SetCapture(l->h);
        return;
    }
    int sub;
    UINT flags;
    int i = hit_row(l, &o, x, y, &sub, &flags);
    BOOL ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0, shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    BOOL multi = !(style_of(l) & LVS_SINGLESEL);
    if (right) {
        if (i >= 0 && !(l->rows[i].state & LVIS_SELECTED)) { select_only(l, i); l->mark = i; }
        else if (i >= 0) change_state(l, i, LVIS_FOCUSED, LVIS_FOCUSED);
        redraw(l);
        notify_activate(l, NM_RCLICK, i, sub, p);
        return;
    }
    if (dbl) {
        notify_activate(l, NM_DBLCLK, i, sub, p);
        if (i >= 0) notify_activate(l, LVN_ITEMACTIVATE, i, sub, p);
        return;
    }
    if (i < 0) {
        if (!ctrl) select_only(l, -1);
    } else if (multi && shift) {
        select_range(l, l->mark >= 0 ? l->mark : i, i);
        change_state(l, i, LVIS_FOCUSED, LVIS_FOCUSED);
    } else if (multi && ctrl) {
        change_state(l, i, (l->rows[i].state & LVIS_SELECTED) ? LVIS_FOCUSED : LVIS_SELECTED | LVIS_FOCUSED,
                     LVIS_SELECTED | LVIS_FOCUSED);
        l->mark = i;
    } else {
        select_only(l, i);
        l->mark = i;
    }
    redraw(l);
    notify_activate(l, NM_CLICK, i, sub, p);
}

static void mouse_move(struct lv *l, int x, int y) {
    struct layout o;
    layout(l, &o);
    switch (l->drag) {
    case DRAG_COLUMN: {
        int w = l->drag_value + x - l->drag_start;
        if (w < 8) w = 8;
        if (w != l->cols[l->drag_col].width) { l->cols[l->drag_col].width = w; redraw(l); }
        break;
    }
    case DRAG_VTHUMB: {
        int len = o.vbar.bottom - o.vbar.top, total = l->nrows, page = o.per_page;
        if (total <= page) break;
        int tl = (int)((long long)len * page / total);
        if (tl < 20) tl = 20;
        if (len - tl <= 0) break;
        int top = l->drag_value + (int)((long long)(y - l->drag_start) * (total - page) / (len - tl));
        if (top != l->top) scroll_to(l, top);
        break;
    }
    case DRAG_HTHUMB: {
        int len = o.hbar.right - o.hbar.left, total = total_width(l), page = o.list.right - o.list.left;
        if (total <= page) break;
        int tl = (int)((long long)len * page / total);
        if (tl < 20) tl = 20;
        if (len - tl <= 0) break;
        l->xoff = l->drag_value + (int)((long long)(x - l->drag_start) * (total - page) / (len - tl));
        clamp_scroll(l);
        redraw(l);
        break;
    }
    case DRAG_HEADER: {
        POINT p = { x, y };
        BOOL in = PtInRect(&o.header, p) && header_col(l, &o, x) == l->drag_col;
        if (in != l->drag_pressed) { l->drag_pressed = in; redraw(l); }
        break;
    }
    default:
        break;
    }
}

static void mouse_up(struct lv *l, int x, int y) {
    (void)x; (void)y;
    enum drag d = l->drag;
    l->drag = DRAG_NONE;
    if (GetCapture() == l->h) ReleaseCapture();
    if (d == DRAG_HEADER) {
        BOOL pressed = l->drag_pressed;
        l->drag_pressed = FALSE;
        redraw(l);
        if (pressed && l->drag_col >= 0) notify_lv(l, LVN_COLUMNCLICK, -1, l->drag_col, 0, 0, 0, (POINT){ x, y });
    }
}

/* ---- Teclado ---- */

static void move_focus(struct lv *l, int to) {
    if (l->nrows == 0) return;
    if (to < 0) to = 0;
    if (to >= l->nrows) to = l->nrows - 1;
    BOOL ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0, shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    BOOL multi = !(style_of(l) & LVS_SINGLESEL);
    if (multi && shift) {
        select_range(l, l->mark >= 0 ? l->mark : to, to);
        change_state(l, to, LVIS_FOCUSED, LVIS_FOCUSED);
    } else if (multi && ctrl) {
        change_state(l, to, LVIS_FOCUSED, LVIS_FOCUSED);
    } else {
        select_only(l, to);
        l->mark = to;
    }
    ensure_visible(l, to);
    redraw(l);
}

static void key_down(struct lv *l, UINT vk) {
    NMLVKEYDOWN kd;
    ZeroMemory(&kd, sizeof(kd));
    kd.wVKey = (WORD)vk;
    cc_notify(l->h, LVN_KEYDOWN, &kd.hdr);
    struct layout o;
    layout(l, &o);
    int f = l->focus;
    switch (vk) {
    case VK_DOWN: move_focus(l, f < 0 ? 0 : f + 1); break;
    case VK_UP: move_focus(l, f < 0 ? 0 : f - 1); break;
    case VK_HOME: move_focus(l, 0); break;
    case VK_END: move_focus(l, l->nrows - 1); break;
    case VK_NEXT: move_focus(l, (f < 0 ? 0 : f) + o.per_page - 1); break;
    case VK_PRIOR: move_focus(l, (f < 0 ? 0 : f) - o.per_page + 1); break;
    case VK_SPACE:
        if (f >= 0 && (GetKeyState(VK_CONTROL) & 0x8000)) {
            change_state(l, f, (l->rows[f].state & LVIS_SELECTED) ? 0 : LVIS_SELECTED, LVIS_SELECTED);
            redraw(l);
        }
        break;
    case VK_RETURN: {
        POINT p = { 0, 0 };
        notify_activate(l, NM_RETURN, f, 0, p);
        if (f >= 0) notify_activate(l, LVN_ITEMACTIVATE, f, 0, p);
        break;
    }
    case 'A':
        if ((GetKeyState(VK_CONTROL) & 0x8000) && !(style_of(l) & LVS_SINGLESEL)) {
            for (int i = 0; i < l->nrows; i++) change_state(l, i, LVIS_SELECTED, LVIS_SELECTED);
            redraw(l);
        }
        break;
    default:
        break;
    }
}

/* Escribir letras busca el elemento que empieza así. */
static void type_search(struct lv *l, WCHAR c) {
    if (c < 32 || l->nrows == 0) return;
    DWORD now = GetTickCount();
    if (now - l->search_time > 1000) l->search_n = 0;
    l->search_time = now;
    if (l->search_n < 63) l->search[l->search_n++] = c;
    l->search[l->search_n] = 0;
    WCHAR buf[TEXT_MAX];
    int start = l->focus < 0 ? 0 : (l->search_n == 1 ? l->focus + 1 : l->focus);
    for (int k = 0; k < l->nrows; k++) {
        int i = (start + k) % l->nrows;
        LPCWSTR t = item_text(l, i, 0, buf);
        if (CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE, t, min(lstrlenW(t), l->search_n), l->search, l->search_n) == CSTR_EQUAL) {
            select_only(l, i);
            l->mark = i;
            ensure_visible(l, i);
            redraw(l);
            return;
        }
    }
}

static int find_item(struct lv *l, int start, const LVFINDINFOW *fi) {
    if (fi == NULL) return -1;
    WCHAR buf[TEXT_MAX];
    for (int i = start + 1; i < l->nrows; i++) {
        if ((fi->flags & LVFI_PARAM) && l->rows[i].lp == fi->lParam) return i;
        if ((fi->flags & (LVFI_STRING | LVFI_PARTIAL)) && fi->psz != NULL) {
            LPCWSTR t = item_text(l, i, 0, buf);
            int n = lstrlenW(fi->psz);
            if (fi->flags & LVFI_PARTIAL) {
                if (CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE, t, min(lstrlenW(t), n), fi->psz, n) == CSTR_EQUAL) return i;
            } else if (lstrcmpiW(t, fi->psz) == 0) {
                return i;
            }
        }
    }
    if (fi->flags & LVFI_WRAP) {
        for (int i = 0; i <= start && i < l->nrows; i++) {
            if ((fi->flags & LVFI_PARAM) && l->rows[i].lp == fi->lParam) return i;
        }
    }
    return -1;
}

static int next_item(struct lv *l, int start, UINT flags) {
    struct layout o;
    layout(l, &o);
    if (flags & LVNI_ABOVE) return start > 0 ? start - 1 : -1;
    for (int i = start + 1; i < l->nrows; i++) {
        UINT st = l->rows[i].state;
        if ((flags & LVNI_SELECTED) && !(st & LVIS_SELECTED)) continue;
        if ((flags & LVNI_FOCUSED) && !(st & LVIS_FOCUSED)) continue;
        if ((flags & LVNI_CUT) && !(st & LVIS_CUT)) continue;
        if ((flags & LVNI_DROPHILITED) && !(st & LVIS_DROPHILITED)) continue;
        return i;
    }
    return -1;
}

/* ANSI: lo pasan programas viejos. Se convierte el texto. */
static LRESULT item_a(struct lv *l, UINT msg, WPARAM wp, LVITEMA *a) {
    if (a == NULL) return 0;
    LVITEMW w;
    CopyMemory(&w, a, sizeof(w));
    WCHAR *t = NULL;
    WCHAR out[TEXT_MAX];
    BOOL get = msg == LVM_GETITEMA || msg == LVM_GETITEMTEXTA;
    if (!get && (a->mask & LVIF_TEXT) && a->pszText != LPSTR_TEXTCALLBACKA) w.pszText = t = cc_dup_a(a->pszText);
    else if (!get && (a->mask & LVIF_TEXT)) w.pszText = LPSTR_TEXTCALLBACKW;
    if (get) { w.pszText = out; w.cchTextMax = TEXT_MAX; out[0] = 0; }
    LRESULT r = 0;
    switch (msg) {
    case LVM_INSERTITEMA: r = insert_row(l, &w); break;
    case LVM_SETITEMA: r = set_item(l, &w); break;
    case LVM_SETITEMTEXTA: w.iItem = (int)wp; w.mask = LVIF_TEXT; r = set_item(l, &w); break;
    case LVM_GETITEMA: r = get_item(l, &w); break;
    case LVM_GETITEMTEXTA: w.iItem = (int)wp; w.mask = LVIF_TEXT; get_item(l, &w); r = lstrlenW(out); break;
    }
    if (get) {
        int mask = a->mask;
        LPSTR keep = a->pszText;
        int max = a->cchTextMax;
        CopyMemory(a, &w, sizeof(w));
        a->mask = mask;
        a->pszText = keep;
        a->cchTextMax = max;
        if (keep != NULL && max > 0) WideCharToMultiByte(CP_ACP, 0, out, -1, keep, max, NULL, NULL), keep[max - 1] = 0;
    }
    cc_free(t);
    return r;
}

static LRESULT CALLBACK listview_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    struct lv *l = LV(h);
    if (l == NULL) {
        if (msg == WM_NCCREATE) {
            l = cc_alloc(sizeof(*l));
            if (l == NULL) return FALSE;
            l->h = h;
            l->focus = l->mark = -1;
            l->bk = CLR_NONE;
            l->text = CLR_DEFAULT;
            l->textbk = CLR_DEFAULT;
            l->font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
            SetWindowLongPtrW(h, 0, (LONG_PTR)l);
            return TRUE;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }
    switch (msg) {
    case WM_CREATE:
        l->header = CreateWindowExW(0, WC_HEADERW, NULL, WS_CHILD, 0, 0, 0, 0, h, NULL, comctl_self, NULL);
        return 0;
    case WM_NCDESTROY:
        delete_all(l);
        for (int i = 0; i < l->ncols; i++) cc_free(l->cols[i].text);
        cc_free(l->rows);
        if (!(GetWindowLongW(h, GWL_STYLE) & LVS_SHAREIMAGELISTS)) {
            if (l->small) ImageList_Destroy(l->small);
            if (l->normal) ImageList_Destroy(l->normal);
            if (l->state) ImageList_Destroy(l->state);
        }
        SetWindowLongPtrW(h, 0, 0);
        cc_free(l);
        return 0;
    case WM_PAINT: paint(l); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: clamp_scroll(l); redraw(l); return 0;
    case WM_STYLECHANGED: redraw(l); return 0;
    case WM_SETFONT: l->font = wp ? (HFONT)wp : (HFONT)GetStockObject(DEFAULT_GUI_FONT); if (lp) redraw(l); return 0;
    case WM_GETFONT: return (LRESULT)l->font;
    case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS;
    case WM_SETFOCUS: {
        l->has_focus = TRUE;
        NMHDR nm;
        cc_notify(h, NM_SETFOCUS, &nm);
        redraw(l);
        return 0;
    }
    case WM_KILLFOCUS: {
        l->has_focus = FALSE;
        NMHDR nm;
        cc_notify(h, NM_KILLFOCUS, &nm);
        redraw(l);
        return 0;
    }
    case WM_LBUTTONDOWN: mouse_down(l, (short)LOWORD(lp), (short)HIWORD(lp), FALSE, FALSE); return 0;
    case WM_LBUTTONDBLCLK: mouse_down(l, (short)LOWORD(lp), (short)HIWORD(lp), FALSE, TRUE); return 0;
    case WM_RBUTTONDOWN: mouse_down(l, (short)LOWORD(lp), (short)HIWORD(lp), TRUE, FALSE); return 0;
    case WM_MOUSEMOVE: if (l->drag != DRAG_NONE) mouse_move(l, (short)LOWORD(lp), (short)HIWORD(lp)); return 0;
    case WM_LBUTTONUP: mouse_up(l, (short)LOWORD(lp), (short)HIWORD(lp)); return 0;
    case WM_MOUSEWHEEL: scroll_to(l, l->top - 3 * (short)HIWORD(wp) / WHEEL_DELTA); return 0;
    case WM_KEYDOWN: key_down(l, (UINT)wp); return 0;
    case WM_CHAR: type_search(l, (WCHAR)wp); return 0;

    case CCM_SETUNICODEFORMAT: return TRUE;
    case CCM_GETUNICODEFORMAT: return TRUE;
    case CCM_SETVERSION: return 6;
    case CCM_GETVERSION: return 6;
    case LVM_SETIMAGELIST: {
        HIMAGELIST old;
        if (wp == LVSIL_SMALL) { old = l->small; l->small = (HIMAGELIST)lp; }
        else if (wp == LVSIL_STATE) { old = l->state; l->state = (HIMAGELIST)lp; }
        else { old = l->normal; l->normal = (HIMAGELIST)lp; }
        redraw(l);
        return (LRESULT)old;
    }
    case LVM_GETIMAGELIST: return (LRESULT)(wp == LVSIL_SMALL ? l->small : wp == LVSIL_STATE ? l->state : l->normal);
    case LVM_SETEXTENDEDLISTVIEWSTYLE: {
        DWORD old = l->exstyle, mask = wp ? (DWORD)wp : 0xffffffffu;
        l->exstyle = (old & ~mask) | ((DWORD)lp & mask);
        redraw(l);
        return old;
    }
    case LVM_GETEXTENDEDLISTVIEWSTYLE: return l->exstyle;
    case LVM_SETBKCOLOR: l->bk = (COLORREF)lp; redraw(l); return TRUE;
    case LVM_GETBKCOLOR: return l->bk == CLR_NONE ? C_BG : l->bk;
    case LVM_SETTEXTCOLOR: l->text = (COLORREF)lp; redraw(l); return TRUE;
    case LVM_GETTEXTCOLOR: return l->text == CLR_DEFAULT ? C_TEXT : l->text;
    case LVM_SETTEXTBKCOLOR: l->textbk = (COLORREF)lp; return TRUE;
    case LVM_GETTEXTBKCOLOR: return l->textbk;
    case LVM_GETHEADER: return (LRESULT)l->header;
    case LVM_GETVIEW: {
        DWORD t = style_of(l) & LVS_TYPEMASK;
        return t == LVS_REPORT ? LV_VIEW_DETAILS : t == LVS_SMALLICON ? LV_VIEW_SMALLICON : t == LVS_LIST ? LV_VIEW_LIST : LV_VIEW_ICON;
    }
    case LVM_SETVIEW: {
        DWORD t = wp == LV_VIEW_DETAILS ? LVS_REPORT : wp == LV_VIEW_SMALLICON ? LVS_SMALLICON : wp == LV_VIEW_LIST ? LVS_LIST : LVS_ICON;
        SetWindowLongW(h, GWL_STYLE, (LONG)((style_of(l) & ~LVS_TYPEMASK) | t));
        redraw(l);
        return 1;
    }

    case LVM_INSERTCOLUMNW: return insert_col(l, (int)wp, (const LVCOLUMNW *)lp);
    case LVM_INSERTCOLUMNA: {
        const LVCOLUMNA *a = (const LVCOLUMNA *)lp;
        if (a == NULL) return -1;
        LVCOLUMNW w;
        CopyMemory(&w, a, sizeof(w));
        WCHAR *t = (a->mask & LVCF_TEXT) ? cc_dup_a(a->pszText) : NULL;
        w.pszText = t;
        LRESULT r = insert_col(l, (int)wp, &w);
        cc_free(t);
        return r;
    }
    case LVM_DELETECOLUMN: return delete_col(l, (int)wp);
    case LVM_SETCOLUMNW: return set_col(l, (int)wp, (const LVCOLUMNW *)lp);
    case LVM_GETCOLUMNW: return get_col(l, (int)wp, (LVCOLUMNW *)lp);
    case LVM_GETCOLUMNWIDTH: return wp < (WPARAM)l->ncols ? l->cols[wp].width : 0;
    case LVM_SETCOLUMNWIDTH: return set_col_width(l, (int)wp, (short)LOWORD(lp));
    case LVM_GETCOLUMNORDERARRAY: {
        int *out = (int *)lp;
        if (out == NULL) return FALSE;
        for (int i = 0; i < (int)wp && i < l->ncols; i++) out[i] = l->order[i];
        return TRUE;
    }
    case LVM_SETCOLUMNORDERARRAY: {
        const int *in = (const int *)lp;
        if (in == NULL || (int)wp != l->ncols) return FALSE;
        for (int i = 0; i < l->ncols; i++) if (in[i] < 0 || in[i] >= l->ncols) return FALSE;
        for (int i = 0; i < l->ncols; i++) l->order[i] = in[i];
        redraw(l);
        return TRUE;
    }

    case LVM_INSERTITEMW: return lp ? insert_row(l, (const LVITEMW *)lp) : -1;
    case LVM_SETITEMW: return lp ? set_item(l, (const LVITEMW *)lp) : FALSE;
    case LVM_GETITEMW: return lp ? get_item(l, (LVITEMW *)lp) : FALSE;
    case LVM_INSERTITEMA: case LVM_SETITEMA: case LVM_GETITEMA: case LVM_SETITEMTEXTA: case LVM_GETITEMTEXTA:
        return item_a(l, msg, wp, (LVITEMA *)lp);
    case LVM_SETITEMTEXTW: {
        LVITEMW *it = (LVITEMW *)lp;
        if (it == NULL || (int)wp < 0 || (int)wp >= l->nrows) return FALSE;
        set_cell_text(&l->rows[wp], it->iSubItem, it->pszText);
        redraw(l);
        return TRUE;
    }
    case LVM_GETITEMTEXTW: {
        LVITEMW *it = (LVITEMW *)lp;
        if (it == NULL || (int)wp < 0 || (int)wp >= l->nrows) return 0;
        WCHAR buf[TEXT_MAX];
        LPCWSTR t = item_text(l, (int)wp, it->iSubItem, buf);
        if (it->pszText != NULL && it->cchTextMax > 0) lstrcpynW(it->pszText, t, it->cchTextMax);
        return it->pszText != NULL ? lstrlenW(it->pszText) : 0;
    }
    case LVM_SETITEMSTATE: {
        LVITEMW *it = (LVITEMW *)lp;
        if (it == NULL) return FALSE;
        if ((int)wp == -1) {
            for (int i = 0; i < l->nrows; i++) change_state(l, i, it->state, it->stateMask);
        } else {
            if ((int)wp < 0 || (int)wp >= l->nrows) return FALSE;
            change_state(l, (int)wp, it->state, it->stateMask);
            if ((it->stateMask & LVIS_SELECTED) && (it->state & LVIS_SELECTED)) l->mark = (int)wp;
        }
        redraw(l);
        return TRUE;
    }
    case LVM_GETITEMSTATE: return (int)wp >= 0 && (int)wp < l->nrows ? (l->rows[wp].state & (UINT)lp) : 0;
    case LVM_GETITEMCOUNT: return l->nrows;
    case LVM_SETITEMCOUNT: {
        int n = (int)wp;
        if (n > l->cap && n <= MAX_ROWS) {
            struct row *r = cc_realloc(l->rows, (size_t)n * sizeof(struct row));
            if (r != NULL) { l->rows = r; l->cap = n; }
        }
        return TRUE;
    }
    case LVM_DELETEITEM: return delete_row(l, (int)wp);
    case LVM_DELETEALLITEMS: delete_all(l); return TRUE;
    case LVM_GETNEXTITEM: return next_item(l, (int)wp, (UINT)LOWORD(lp));
    case LVM_GETSELECTEDCOUNT: {
        int n = 0;
        for (int i = 0; i < l->nrows; i++) if (l->rows[i].state & LVIS_SELECTED) n++;
        return n;
    }
    case LVM_GETSELECTIONMARK: return l->mark;
    case LVM_SETSELECTIONMARK: { int old = l->mark; l->mark = (int)lp; return old; }
    case LVM_ENSUREVISIBLE: if ((int)wp >= 0 && (int)wp < l->nrows) { ensure_visible(l, (int)wp); redraw(l); } return TRUE;
    case LVM_GETTOPINDEX: return l->top;
    case LVM_GETCOUNTPERPAGE: { struct layout o; layout(l, &o); return o.per_page; }
    case LVM_SCROLL: {
        int dy = (int)lp;
        if (dy) scroll_to(l, l->top + dy / row_h(l) + (dy % row_h(l) ? (dy > 0 ? 1 : -1) : 0));
        if ((int)wp) { l->xoff += (int)wp; clamp_scroll(l); redraw(l); }
        return TRUE;
    }
    case LVM_REDRAWITEMS: case LVM_UPDATE: case LVM_ARRANGE: redraw(l); return TRUE;
    case LVM_SORTITEMS: sort_rows(l, (PFNLVCOMPARE)lp, (LPARAM)wp, FALSE); return TRUE;
    case LVM_SORTITEMSEX: sort_rows(l, (PFNLVCOMPARE)lp, (LPARAM)wp, TRUE); return TRUE;
    case LVM_FINDITEMW: return find_item(l, (int)wp, (const LVFINDINFOW *)lp);
    case LVM_GETITEMRECT: case LVM_GETSUBITEMRECT: {
        RECT *r = (RECT *)lp;
        if (r == NULL || (int)wp < 0 || (int)wp >= l->nrows) return FALSE;
        struct layout o;
        layout(l, &o);
        if (msg == LVM_GETSUBITEMRECT && r->top > 0 && r->top < l->ncols) {
            int c = r->top, x = col_left(l, &o, c), rh = row_h(l);
            int y = o.list.top + ((int)wp - l->top) * rh;
            SetRect(r, x, y, x + col_width(l, c), y + rh);
            return TRUE;
        }
        item_rect(l, &o, (int)wp, r->left, r);
        return TRUE;
    }
    case LVM_HITTEST: case LVM_SUBITEMHITTEST: {
        LVHITTESTINFO *hi = (LVHITTESTINFO *)lp;
        if (hi == NULL) return -1;
        struct layout o;
        layout(l, &o);
        int sub;
        UINT flags;
        hi->iItem = hit_row(l, &o, hi->pt.x, hi->pt.y, &sub, &flags);
        hi->flags = flags;
        if (msg == LVM_SUBITEMHITTEST) hi->iSubItem = sub;
        return hi->iItem;
    }
    case LVM_GETSTRINGWIDTHW: return lp ? text_width(l, (LPCWSTR)lp) : 0;
    case LVM_GETORIGIN: { POINT *p = (POINT *)lp; if (p) { p->x = l->xoff; p->y = 0; } return report(l) ? FALSE : TRUE; }
    case LVM_GETVIEWRECT: {
        RECT *r = (RECT *)lp;
        if (r == NULL) return FALSE;
        SetRect(r, 0, 0, total_width(l), l->nrows * row_h(l));
        return TRUE;
    }
    case LVM_APPROXIMATEVIEWRECT: return MAKELONG(total_width(l), l->nrows * row_h(l) + header_h(l));
    case LVM_GETITEMSPACING: return MAKELONG(76, row_h(l));
    case LVM_SETICONSPACING: return MAKELONG(76, 76);
    case LVM_EDITLABELW: case LVM_EDITLABELA: case LVM_GETEDITCONTROL: return 0;
    case LVM_GETISEARCHSTRINGW: return 0;
    case LVM_SETHOTITEM: case LVM_GETHOTITEM: return -1;
    case LVM_SETCALLBACKMASK: case LVM_SETITEMPOSITION: case LVM_SETITEMPOSITION32: return TRUE;
    case LVM_GETCALLBACKMASK: return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* El encabezado como ventana aparte existe solo para quien lo pida con
 * LVM_GETHEADER (la lista lo dibuja ella misma). Responde lo básico. */
static LRESULT CALLBACK header_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    HWND parent = GetParent(h);
    struct lv *l = parent != NULL ? LV(parent) : NULL;
    switch (msg) {
    case HDM_GETITEMCOUNT: return l ? l->ncols : 0;
    case HDM_GETITEMRECT: {
        RECT *r = (RECT *)lp;
        if (l == NULL || r == NULL || (int)wp < 0 || (int)wp >= l->ncols) return FALSE;
        struct layout o;
        layout(l, &o);
        int x = col_left(l, &o, (int)wp);
        SetRect(r, x, o.header.top, x + l->cols[wp].width, o.header.bottom);
        return TRUE;
    }
    case HDM_GETORDERARRAY: return l ? SendMessageW(parent, LVM_GETCOLUMNORDERARRAY, wp, lp) : FALSE;
    case HDM_SETORDERARRAY: return l ? SendMessageW(parent, LVM_SETCOLUMNORDERARRAY, wp, lp) : FALSE;
    case HDM_GETITEMW: {
        HDITEMW *it = (HDITEMW *)lp;
        if (l == NULL || it == NULL || (int)wp < 0 || (int)wp >= l->ncols) return FALSE;
        if (it->mask & HDI_WIDTH) it->cxy = l->cols[wp].width;
        if (it->mask & HDI_FORMAT) it->fmt = l->cols[wp].fmt;
        if ((it->mask & HDI_TEXT) && it->pszText && it->cchTextMax > 0) lstrcpynW(it->pszText, l->cols[wp].text, it->cchTextMax);
        if (it->mask & HDI_ORDER) for (int i = 0; i < l->ncols; i++) if (l->order[i] == (int)wp) it->iOrder = i;
        return TRUE;
    }
    case HDM_SETITEMW: {
        const HDITEMW *it = (const HDITEMW *)lp;
        if (l == NULL || it == NULL || (int)wp < 0 || (int)wp >= l->ncols) return FALSE;
        if (it->mask & HDI_WIDTH) l->cols[wp].width = it->cxy;
        if (it->mask & HDI_FORMAT) l->cols[wp].fmt = it->fmt;
        redraw(l);
        return TRUE;
    }
    case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h, &ps); EndPaint(h, &ps); return 0; }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void listview_register(void) {
    WNDCLASSEXW wc = { sizeof(wc), CS_GLOBALCLASS | CS_DBLCLKS, listview_proc, 0, sizeof(void *), comctl_self, NULL,
                       NULL, NULL, NULL, WC_LISTVIEWW, NULL };
    RegisterClassExW(&wc);
    WNDCLASSEXW hc = { sizeof(hc), CS_GLOBALCLASS, header_proc, 0, 0, comctl_self, NULL, NULL, NULL, NULL, WC_HEADERW, NULL };
    RegisterClassExW(&hc);
}
