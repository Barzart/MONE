/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* La casilla de texto ("Edit") de la user32.dll de MONE: de una línea y de
 * varias (como la del Bloc de notas), con cursor, selección con el mouse y
 * el teclado, portapapeles, deshacer, ajuste de línea y barras de
 * desplazamiento. El texto se guarda como en Windows: las líneas terminan
 * en "\r\n". */
#define WINUSERAPI
#include <windows.h>
#include "gdi_mone.h"
#include "user32_int.h"

#define SCROLL_W   14      /* Ancho de las barras de desplazamiento. */
#define MIN_THUMB  20
#define DEFAULT_LIMIT 30000
#define MAX_LIMIT  0x7ffffffe

struct line { int start, len; };   /* len sin el salto de línea. */

struct edit {
    WCHAR *buf;
    int len, cap, limit;
    int anchor, caret;      /* La selección va de anchor a caret. */
    int top;                /* Primera línea que se ve. */
    int xoff;               /* Desplazamiento a lo ancho, en puntos. */
    int want_x;             /* Columna (en puntos) para subir y bajar. */
    HFONT font;
    int lh;                 /* Alto de una línea. */
    struct line *lines;
    int nlines, lines_cap;
    BOOL modified, dragging, readonly;
    int drag_bar;           /* 1: barra vertical, 2: horizontal. */
    int drag_from, drag_value;
    int margin_l, margin_r;
    WCHAR password;
    /* Deshacer: el texto y la selección de antes del último cambio. */
    WCHAR *undo;
    int undo_len, undo_anchor, undo_caret;
    BOOL can_undo;
    int width_max;          /* La línea más ancha (sin ajuste de línea). */
};

static struct edit *E(struct wnd *w) { return w->data; }
static BOOL multi(struct wnd *w) { return (w->style & ES_MULTILINE) != 0; }
static BOOL wraps(struct wnd *w) { return multi(w) && !(w->style & (WS_HSCROLL | ES_AUTOHSCROLL)); }
static BOOL has_vbar(struct wnd *w) { return multi(w) && (w->style & WS_VSCROLL); }
static BOOL has_hbar(struct wnd *w) { return multi(w) && (w->style & WS_HSCROLL); }
static int sel_lo(struct edit *e) { return min(e->anchor, e->caret); }
static int sel_hi(struct edit *e) { return max(e->anchor, e->caret); }

static int border(struct wnd *w) {
    if (w->exstyle & WS_EX_CLIENTEDGE) return 2;
    return (w->style & WS_BORDER) || !multi(w) ? 1 : 0;
}

/* El área donde va el texto (sin bordes ni barras). */
static RECT text_rect(struct wnd *w) {
    RECT r;
    GetClientRect(w->handle, &r);
    int b = border(w);
    InflateRect(&r, -b, -b);
    if (has_vbar(w)) r.right -= SCROLL_W;
    if (has_hbar(w)) r.bottom -= SCROLL_W;
    r.left += E(w)->margin_l + 2;
    r.right -= E(w)->margin_r + 1;
    if (r.right < r.left) r.right = r.left;
    if (r.bottom < r.top) r.bottom = r.top;
    return r;
}

static int visible_lines(struct wnd *w) {
    RECT r = text_rect(w);
    return max((r.bottom - r.top) / E(w)->lh, 1);
}

/* Ancho de una letra en la posición x (los tabuladores van a la próxima
 * marca, cada 8 espacios). */
static int char_w(struct edit *e, WCHAR c, int x) {
    if (e->password) return MoneTextWidth(e->font, &e->password, 1);
    if (c == '\t') {
        int tab = max(MoneTextWidth(e->font, L" ", 1) * 8, 8);
        return tab - x % tab;
    }
    return MoneTextWidth(e->font, &c, 1);
}

static int text_x(struct edit *e, int start, int n) {
    int x = 0;
    for (int i = 0; i < n; i++) x += char_w(e, e->buf[start + i], x);
    return x;
}

static BOOL add_line(struct edit *e, int start, int len) {
    if (e->nlines == e->lines_cap) {
        int cap = e->lines_cap ? e->lines_cap * 2 : 64;
        struct line *l = alloc((size_t)cap * sizeof(*l));
        if (l == NULL) return FALSE;
        if (e->nlines) CopyMemory(l, e->lines, (size_t)e->nlines * sizeof(*l));
        release(e->lines);
        e->lines = l;
        e->lines_cap = cap;
    }
    e->lines[e->nlines].start = start;
    e->lines[e->nlines].len = len;
    e->nlines++;
    return TRUE;
}

/* Parte el texto en líneas: en cada salto y, con ajuste de línea, donde
 * ya no cabe (en el último espacio si hay). */
static void layout(struct wnd *w) {
    struct edit *e = E(w);
    e->nlines = 0;
    e->width_max = 0;
    RECT tr = text_rect(w);
    int width = max(tr.right - tr.left, 1);
    BOOL wrap = wraps(w);
    int i = 0;
    for (;;) {
        int start = i, x = 0, last_space = -1;
        while (i < e->len && e->buf[i] != '\r' && e->buf[i] != '\n') {
            if (!multi(w)) { i++; continue; }
            int cw = char_w(e, e->buf[i], x);
            if (wrap && x + cw > width && i > start) {
                if (last_space >= start) i = last_space + 1;
                break;
            }
            if (e->buf[i] == ' ' || e->buf[i] == '\t') last_space = i;
            x += cw;
            i++;
        }
        if (!multi(w)) { i = e->len; }
        int len = i - start;
        if (!add_line(e, start, len)) return;
        int lw = text_x(e, start, len);
        if (lw > e->width_max) e->width_max = lw;
        if (i >= e->len) break;
        if (e->buf[i] == '\r' || e->buf[i] == '\n') {
            /* Salto de línea: \r\n, \r o \n (y el \r\r\n de los saltos suaves). */
            if (e->buf[i] == '\r' && i + 1 < e->len && e->buf[i + 1] == '\r' && i + 2 < e->len && e->buf[i + 2] == '\n') i += 3;
            else if (e->buf[i] == '\r' && i + 1 < e->len && e->buf[i + 1] == '\n') i += 2;
            else i++;
            if (i >= e->len) { add_line(e, i, 0); break; }
        }
    }
    if (e->nlines == 0) add_line(e, 0, 0);
}

static int line_of(struct edit *e, int pos) {
    int lo = 0, hi = e->nlines - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (e->lines[mid].start <= pos) lo = mid;
        else hi = mid - 1;
    }
    return lo;
}

/* Posición del texto que está más cerca de x en la línea l. */
static int pos_in_line(struct edit *e, int l, int x) {
    struct line *ln = &e->lines[l];
    int cx = 0;
    for (int i = 0; i < ln->len; i++) {
        int cw = char_w(e, e->buf[ln->start + i], cx);
        if (x < cx + cw / 2) return ln->start + i;
        cx += cw;
    }
    return ln->start + ln->len;
}

static POINT pos_xy(struct wnd *w, int pos) {
    struct edit *e = E(w);
    RECT tr = text_rect(w);
    int l = line_of(e, pos);
    POINT p = { tr.left - e->xoff + text_x(e, e->lines[l].start, min(pos - e->lines[l].start, e->lines[l].len)),
                tr.top + (l - e->top) * e->lh };
    if (!multi(w)) {
        int tw = text_x(e, 0, e->len), room = tr.right - tr.left;
        if (tw < room && (w->style & ES_CENTER)) p.x += (room - tw) / 2;
        else if (tw < room && (w->style & ES_RIGHT)) p.x += room - tw;
        p.y = tr.top + (tr.bottom - tr.top - e->lh) / 2;
    }
    return p;
}

static int pos_at(struct wnd *w, int x, int y) {
    struct edit *e = E(w);
    RECT tr = text_rect(w);
    int l = multi(w) ? e->top + (y - tr.top) / e->lh : 0;
    if (y < tr.top && multi(w)) l = e->top - 1;
    l = max(0, min(l, e->nlines - 1));
    int shift = pos_xy(w, e->lines[l].start).x - tr.left + e->xoff;
    return pos_in_line(e, l, x - tr.left + e->xoff - shift);
}

static void notify(struct wnd *w, WORD code) {
    if (w->parent != NULL) wsend(w->parent, w->parent->ansi, WM_COMMAND, MAKEWPARAM(w->id, code), (LPARAM)w->handle);
}

/* Mueve la vista para que se vea el cursor. */
static void scroll_caret(struct wnd *w) {
    struct edit *e = E(w);
    RECT tr = text_rect(w);
    int l = line_of(e, e->caret), vis = visible_lines(w);
    int old_top = e->top, old_x = e->xoff;
    if (multi(w)) {
        if (l < e->top) e->top = l;
        if (l >= e->top + vis) e->top = l - vis + 1;
    }
    int cx = text_x(e, e->lines[l].start, e->caret - e->lines[l].start);
    int room = tr.right - tr.left;
    if (!wraps(w)) {
        if (cx < e->xoff) e->xoff = max(cx - room / 3, 0);
        if (cx > e->xoff + room - 2) e->xoff = cx - room + room / 3;
    } else {
        e->xoff = 0;
    }
    if (e->top != old_top) notify(w, EN_VSCROLL);
    if (e->xoff != old_x) notify(w, EN_HSCROLL);
}

static void clamp_top(struct wnd *w) {
    struct edit *e = E(w);
    e->top = max(0, min(e->top, e->nlines - visible_lines(w)));
}

static void changed_view(struct wnd *w) { InvalidateRect(w->handle, NULL, TRUE); }

static void set_sel(struct wnd *w, int a, int c) {
    struct edit *e = E(w);
    e->anchor = max(0, min(a, e->len));
    e->caret = max(0, min(c, e->len));
    /* Nunca en medio de un \r\n. */
    if (e->caret > 0 && e->caret < e->len && e->buf[e->caret - 1] == '\r' && e->buf[e->caret] == '\n') e->caret--;
    if (e->anchor > 0 && e->anchor < e->len && e->buf[e->anchor - 1] == '\r' && e->buf[e->anchor] == '\n') e->anchor--;
    changed_view(w);
}

static void save_undo(struct edit *e) {
    WCHAR *u = alloc(((size_t)e->len + 1) * sizeof(WCHAR));
    if (u == NULL) { e->can_undo = FALSE; return; }
    if (e->len) CopyMemory(u, e->buf, (size_t)e->len * sizeof(WCHAR));
    release(e->undo);
    e->undo = u;
    e->undo_len = e->len;
    e->undo_anchor = e->anchor;
    e->undo_caret = e->caret;
    e->can_undo = TRUE;
}

static BOOL reserve(struct edit *e, int need) {
    if (need + 1 <= e->cap) return TRUE;
    int cap = max(e->cap * 2, need + 64);
    WCHAR *b = alloc((size_t)cap * sizeof(WCHAR));
    if (b == NULL) return FALSE;
    if (e->len) CopyMemory(b, e->buf, (size_t)e->len * sizeof(WCHAR));
    release(e->buf);
    e->buf = b;
    e->cap = cap;
    return TRUE;
}

/* Cambia la selección por s (n letras). En una casilla de una línea, los
 * saltos de línea no entran. Devuelve FALSE si no cupo todo. */
static BOOL replace_sel(struct wnd *w, LPCWSTR s, int n, BOOL undoable, BOOL from_user) {
    struct edit *e = E(w);
    int lo = sel_lo(e), hi = sel_hi(e);
    WCHAR *clean = NULL;
    if (n > 0 && (!multi(w) || (w->style & (ES_UPPERCASE | ES_LOWERCASE | ES_NUMBER)))) {
        clean = alloc((size_t)n * sizeof(WCHAR));
        if (clean == NULL) return FALSE;
        int k = 0;
        for (int i = 0; i < n; i++) {
            WCHAR c = s[i];
            if (!multi(w) && (c == '\r' || c == '\n')) { if (c == '\n' || (i + 1 < n && s[i + 1] != '\n')) break; continue; }
            if ((w->style & ES_NUMBER) && from_user && (c < '0' || c > '9')) continue;
            if ((w->style & ES_UPPERCASE) && c >= 'a' && c <= 'z') c -= 32;
            if ((w->style & ES_LOWERCASE) && c >= 'A' && c <= 'Z') c += 32;
            clean[k++] = c;
        }
        s = clean;
        n = k;
    }
    BOOL fit = TRUE;
    int room = e->limit - (e->len - (hi - lo));
    if (n > room) { n = max(room, 0); fit = FALSE; }
    if (n == 0 && lo == hi) { release(clean); return fit; }
    if (!reserve(e, e->len - (hi - lo) + n)) { release(clean); return FALSE; }
    if (undoable) save_undo(e);
    MoveMemory(e->buf + lo + n, e->buf + hi, (size_t)(e->len - hi) * sizeof(WCHAR));
    if (n) CopyMemory(e->buf + lo, s, (size_t)n * sizeof(WCHAR));
    e->len += n - (hi - lo);
    e->buf[e->len] = 0;
    e->anchor = e->caret = lo + n;
    release(clean);
    e->modified = TRUE;
    layout(w);
    clamp_top(w);
    scroll_caret(w);
    e->want_x = -1;
    changed_view(w);
    notify(w, EN_UPDATE);
    notify(w, EN_CHANGE);
    if (!fit) notify(w, EN_MAXTEXT);
    return fit;
}

static void set_all(struct wnd *w, LPCWSTR s) {
    struct edit *e = E(w);
    int n = s != NULL ? wlen(s) : 0;
    e->anchor = 0;
    e->caret = e->len;
    int old_limit = e->limit;
    e->limit = MAX_LIMIT; /* WM_SETTEXT no respeta el límite, como en Windows. */
    replace_sel(w, s != NULL ? s : L"", n, FALSE, FALSE);
    e->limit = old_limit;
    e->anchor = e->caret = 0;
    e->top = 0;
    e->xoff = 0;
    e->modified = FALSE;
    e->can_undo = FALSE;
    changed_view(w);
}

/* ---- Movimientos del cursor ---- */

static BOOL is_word(WCHAR c) { return c != ' ' && c != '\t' && c != '\r' && c != '\n'; }

static int word_left(struct edit *e, int p) {
    while (p > 0 && !is_word(e->buf[p - 1])) p--;
    while (p > 0 && is_word(e->buf[p - 1])) p--;
    return p;
}

static int word_right(struct edit *e, int p) {
    while (p < e->len && is_word(e->buf[p])) p++;
    while (p < e->len && !is_word(e->buf[p])) p++;
    return p;
}

static int step_left(struct edit *e, int p) {
    if (p <= 0) return 0;
    p--;
    if (p > 0 && e->buf[p] == '\n' && e->buf[p - 1] == '\r') p--;
    if (p > 0 && e->buf[p] == '\r' && e->buf[p - 1] == '\r') p--; /* \r\r\n */
    if (p > 0 && e->buf[p] >= 0xdc00 && e->buf[p] < 0xe000) p--;
    return p;
}

static int step_right(struct edit *e, int p) {
    if (p >= e->len) return e->len;
    if (e->buf[p] == '\r' && p + 2 < e->len && e->buf[p + 1] == '\r' && e->buf[p + 2] == '\n') return p + 3;
    if (e->buf[p] == '\r' && p + 1 < e->len && e->buf[p + 1] == '\n') return p + 2;
    if (e->buf[p] >= 0xd800 && e->buf[p] < 0xdc00 && p + 1 < e->len) return p + 2;
    return p + 1;
}

static int line_move(struct wnd *w, int lines) {
    struct edit *e = E(w);
    int l = line_of(e, e->caret);
    if (e->want_x < 0) e->want_x = text_x(e, e->lines[l].start, e->caret - e->lines[l].start);
    int t = max(0, min(l + lines, e->nlines - 1));
    if (t == l) return lines < 0 ? e->lines[0].start : e->lines[e->nlines - 1].start + e->lines[e->nlines - 1].len;
    return pos_in_line(e, t, e->want_x);
}

static void move_to(struct wnd *w, int p, BOOL extend, BOOL keep_x) {
    struct edit *e = E(w);
    int x = e->want_x;
    set_sel(w, extend ? e->anchor : p, p);
    if (keep_x) e->want_x = x;
    else e->want_x = -1;
    scroll_caret(w);
}

static void copy_sel(struct wnd *w) {
    struct edit *e = E(w);
    if (e->password || sel_lo(e) == sel_hi(e)) return;
    clipboard_set_text(w->handle, e->buf + sel_lo(e), sel_hi(e) - sel_lo(e));
}

static void paste(struct wnd *w) {
    if (E(w)->readonly) return;
    WCHAR *t = clipboard_get_text(w->handle);
    if (t != NULL) {
        replace_sel(w, t, wlen(t), TRUE, TRUE);
        release(t);
    }
}

static void do_undo(struct wnd *w) {
    struct edit *e = E(w);
    if (!e->can_undo || e->readonly) return;
    /* Lo de ahora pasa a ser lo que se deshace (deshacer dos veces = rehacer). */
    WCHAR *cur = e->buf;
    int cur_len = e->len, a = e->anchor, c = e->caret;
    int cap = e->cap;
    e->buf = e->undo;
    e->len = e->undo_len;
    e->cap = e->undo_len + 1;
    e->undo = cur;
    e->undo_len = cur_len;
    (void)cap;
    if (!reserve(e, e->len)) return;
    e->buf[e->len] = 0;
    e->anchor = min(e->undo_anchor, e->len);
    e->caret = min(e->undo_caret, e->len);
    e->undo_anchor = a;
    e->undo_caret = c;
    e->modified = TRUE;
    layout(w);
    clamp_top(w);
    scroll_caret(w);
    changed_view(w);
    notify(w, EN_CHANGE);
}

/* ---- Barras de desplazamiento ---- */

static RECT vbar_rect(struct wnd *w) {
    RECT r;
    GetClientRect(w->handle, &r);
    int b = border(w);
    InflateRect(&r, -b, -b);
    r.left = r.right - SCROLL_W;
    if (has_hbar(w)) r.bottom -= SCROLL_W;
    return r;
}

static RECT hbar_rect(struct wnd *w) {
    RECT r;
    GetClientRect(w->handle, &r);
    int b = border(w);
    InflateRect(&r, -b, -b);
    r.top = r.bottom - SCROLL_W;
    if (has_vbar(w)) r.right -= SCROLL_W;
    return r;
}

/* El "pulgar" de una barra: dónde va según value de total (se ven page). */
static RECT thumb(RECT bar, BOOL vertical, int value, int total, int page) {
    int len = vertical ? bar.bottom - bar.top : bar.right - bar.left;
    int size = total > 0 ? max(len * page / max(total, 1), MIN_THUMB) : len;
    if (size > len) size = len;
    int range = max(total - page, 1);
    int at = total > page ? (len - size) * value / range : 0;
    RECT t = bar;
    if (vertical) { t.top = bar.top + at; t.bottom = t.top + size; }
    else { t.left = bar.left + at; t.right = t.left + size; }
    InflateRect(&t, vertical ? -3 : 0, vertical ? 0 : -3);
    return t;
}

static int text_width_room(struct wnd *w) { RECT tr = text_rect(w); return tr.right - tr.left; }

static void draw_bars(struct wnd *w, HDC dc) {
    struct edit *e = E(w);
    HBRUSH track = CreateSolidBrush(RGB(0xf0, 0xf1, 0xf4)), knob = CreateSolidBrush(RGB(0xb8, 0xbe, 0xc8));
    if (has_vbar(w)) {
        RECT b = vbar_rect(w);
        FillRect(dc, &b, track);
        RECT t = thumb(b, TRUE, e->top, e->nlines, visible_lines(w));
        FillRect(dc, &t, knob);
    }
    if (has_hbar(w)) {
        RECT b = hbar_rect(w);
        FillRect(dc, &b, track);
        RECT t = thumb(b, FALSE, e->xoff, e->width_max + 20, text_width_room(w));
        FillRect(dc, &t, knob);
    }
    if (has_vbar(w) && has_hbar(w)) {
        RECT v = vbar_rect(w), c = { v.left, v.bottom, v.right, v.bottom + SCROLL_W };
        FillRect(dc, &c, track);
    }
    DeleteObject(track);
    DeleteObject(knob);
}

static void scroll_lines(struct wnd *w, int n) {
    struct edit *e = E(w);
    int old = e->top;
    e->top += n;
    clamp_top(w);
    if (e->top != old) { changed_view(w); notify(w, EN_VSCROLL); }
}

static void scroll_x(struct wnd *w, int x) {
    struct edit *e = E(w);
    int old = e->xoff;
    e->xoff = max(0, min(x, max(e->width_max + 20 - text_width_room(w), 0)));
    if (e->xoff != old) { changed_view(w); notify(w, EN_HSCROLL); }
}

/* Clic en una barra: TRUE si cayó ahí. */
static BOOL bar_click(struct wnd *w, int x, int y) {
    struct edit *e = E(w);
    POINT p = { x, y };
    if (has_vbar(w)) {
        RECT b = vbar_rect(w);
        if (PtInRect(&b, p)) {
            RECT t = thumb(b, TRUE, e->top, e->nlines, visible_lines(w));
            if (y < t.top) scroll_lines(w, -visible_lines(w));
            else if (y >= t.bottom) scroll_lines(w, visible_lines(w));
            else { e->drag_bar = 1; e->drag_from = y; e->drag_value = e->top; SetCapture(w->handle); }
            return TRUE;
        }
    }
    if (has_hbar(w)) {
        RECT b = hbar_rect(w);
        if (PtInRect(&b, p)) {
            RECT t = thumb(b, FALSE, e->xoff, e->width_max + 20, text_width_room(w));
            if (x < t.left) scroll_x(w, e->xoff - text_width_room(w));
            else if (x >= t.right) scroll_x(w, e->xoff + text_width_room(w));
            else { e->drag_bar = 2; e->drag_from = x; e->drag_value = e->xoff; SetCapture(w->handle); }
            return TRUE;
        }
    }
    return FALSE;
}

static void bar_drag(struct wnd *w, int x, int y) {
    struct edit *e = E(w);
    if (e->drag_bar == 1) {
        RECT b = vbar_rect(w);
        RECT t = thumb(b, TRUE, 0, e->nlines, visible_lines(w));
        int free = (b.bottom - b.top) - (t.bottom - t.top);
        int range = max(e->nlines - visible_lines(w), 0);
        if (free > 0) { e->top = e->drag_value + (y - e->drag_from) * range / free; clamp_top(w); changed_view(w); }
    } else {
        RECT b = hbar_rect(w);
        RECT t = thumb(b, FALSE, 0, e->width_max + 20, text_width_room(w));
        int free = (b.right - b.left) - (t.right - t.left);
        int range = max(e->width_max + 20 - text_width_room(w), 0);
        if (free > 0) scroll_x(w, e->drag_value + (x - e->drag_from) * range / free);
    }
}

/* ---- Pintar ---- */

static void draw_run(HDC dc, struct edit *e, int x0, int y, int start, int n, int *x) {
    /* Hasta el próximo tabulador, de una vez. */
    int i = 0;
    while (i < n) {
        int j = i;
        while (j < n && e->buf[start + j] != '\t') j++;
        if (j > i) {
            if (e->password) {
                for (int k = i; k < j; k++) {
                    TextOutW(dc, x0 + *x, y, &e->password, 1);
                    *x += char_w(e, 0, *x);
                }
            } else {
                TextOutW(dc, x0 + *x, y, e->buf + start + i, j - i);
                *x += text_x(e, start + i, j - i);
            }
        }
        if (j < n) { *x += char_w(e, '\t', *x); j++; }
        i = j;
    }
}

static void paint(struct wnd *w) {
    struct edit *e = E(w);
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(w->handle, &ps);
    RECT r;
    GetClientRect(w->handle, &r);
    BOOL disabled = (w->style & WS_DISABLED) != 0;
    HBRUSH bg = NULL;
    if (w->parent != NULL)
        bg = (HBRUSH)wsend(w->parent, w->parent->ansi, (e->readonly || disabled) ? WM_CTLCOLORSTATIC : WM_CTLCOLOREDIT,
                           (WPARAM)dc, (LPARAM)w->handle);
    bg = bg != NULL ? real_brush(bg) : GetSysColorBrush(disabled || e->readonly ? COLOR_BTNFACE : COLOR_WINDOW);
    FillRect(dc, &r, bg);
    if (border(w)) FrameRect(dc, &r, GetSysColorBrush(GetFocus() == w->handle && !multi(w) ? COLOR_HIGHLIGHT : COLOR_BTNSHADOW));
    if (e->font) SelectObject(dc, e->font);
    SetBkMode(dc, TRANSPARENT);
    RECT tr = text_rect(w);
    BOOL show_sel = GetFocus() == w->handle || (w->style & ES_NOHIDESEL);
    int lo = sel_lo(e), hi = sel_hi(e);
    HBRUSH hl = GetSysColorBrush(GetFocus() == w->handle ? COLOR_HIGHLIGHT : COLOR_BTNFACE);
    int vis = multi(w) ? visible_lines(w) + 1 : 1;
    for (int k = 0; k < vis && e->top + k < e->nlines; k++) {
        int l = multi(w) ? e->top + k : 0;
        struct line *ln = &e->lines[l];
        POINT p = pos_xy(w, ln->start);
        int y = p.y, x0 = p.x;
        if (y >= tr.bottom) break;
        /* Lo seleccionado de esta línea (y el salto, si entra). */
        int s0 = max(lo, ln->start), s1 = min(hi, ln->start + ln->len);
        if (show_sel && lo != hi && s0 <= s1 && !(s0 == s1 && !(hi > ln->start + ln->len && lo <= ln->start + ln->len))) {
            int a = x0 + text_x(e, ln->start, s0 - ln->start);
            int b = x0 + text_x(e, ln->start, s1 - ln->start);
            if (hi > ln->start + ln->len && l + 1 < e->nlines) b += 6; /* El salto de línea. */
            RECT sr = { max(a, tr.left), y, min(b, tr.right), y + e->lh };
            if (sr.right > sr.left) FillRect(dc, &sr, hl);
        }
        int x = 0;
        SetTextColor(dc, GetSysColor(disabled ? COLOR_GRAYTEXT : COLOR_WINDOWTEXT));
        if (show_sel && lo < ln->start + ln->len && hi > ln->start && lo != hi) {
            int a = max(lo, ln->start) - ln->start, b = min(hi, ln->start + ln->len) - ln->start;
            draw_run(dc, e, x0, y, ln->start, a, &x);
            SetTextColor(dc, GetSysColor(GetFocus() == w->handle ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT));
            draw_run(dc, e, x0, y, ln->start + a, b - a, &x);
            SetTextColor(dc, GetSysColor(disabled ? COLOR_GRAYTEXT : COLOR_WINDOWTEXT));
            draw_run(dc, e, x0, y, ln->start + b, ln->len - b, &x);
        } else {
            draw_run(dc, e, x0, y, ln->start, ln->len, &x);
        }
    }
    if (GetFocus() == w->handle && !disabled) {
        POINT c = pos_xy(w, e->caret);
        if (c.x >= tr.left - 1 && c.x <= tr.right && c.y >= tr.top - 1 && c.y < tr.bottom) {
            RECT cr = { c.x, max(c.y, tr.top), c.x + 1, min(c.y + e->lh, tr.bottom) };
            FillRect(dc, &cr, GetSysColorBrush(COLOR_WINDOWTEXT));
        }
    }
    /* Lo que se salió de la zona del texto (márgenes y bordes) se vuelve a pintar. */
    int b = border(w);
    RECT m1 = { b, b, tr.left, r.bottom - b }, m2 = { tr.right, b, (has_vbar(w) ? vbar_rect(w).left : r.right - b), r.bottom - b };
    FillRect(dc, &m1, bg);
    FillRect(dc, &m2, bg);
    if (multi(w)) {
        RECT m3 = { b, tr.bottom, (has_vbar(w) ? vbar_rect(w).left : r.right - b), has_hbar(w) ? hbar_rect(w).top : r.bottom - b };
        if (m3.bottom > m3.top) FillRect(dc, &m3, bg);
    }
    draw_bars(w, dc);
    EndPaint(w->handle, &ps);
}

/* ---- Teclado ---- */

static BOOL key_down(struct wnd *w, UINT vk) {
    struct edit *e = E(w);
    BOOL shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
    switch (vk) {
    case VK_LEFT:
        if (!shift && sel_lo(e) != sel_hi(e)) move_to(w, sel_lo(e), FALSE, FALSE);
        else move_to(w, ctrl ? word_left(e, e->caret) : step_left(e, e->caret), shift, FALSE);
        return TRUE;
    case VK_RIGHT:
        if (!shift && sel_lo(e) != sel_hi(e)) move_to(w, sel_hi(e), FALSE, FALSE);
        else move_to(w, ctrl ? word_right(e, e->caret) : step_right(e, e->caret), shift, FALSE);
        return TRUE;
    case VK_UP: case VK_DOWN:
        if (!multi(w)) return FALSE;
        if (ctrl) { scroll_lines(w, vk == VK_UP ? -1 : 1); return TRUE; }
        move_to(w, line_move(w, vk == VK_UP ? -1 : 1), shift, TRUE);
        return TRUE;
    case VK_PRIOR: case VK_NEXT:
        if (!multi(w)) return FALSE;
        move_to(w, line_move(w, (vk == VK_PRIOR ? -1 : 1) * visible_lines(w)), shift, TRUE);
        return TRUE;
    case VK_HOME: {
        int l = line_of(e, e->caret);
        move_to(w, ctrl ? 0 : e->lines[l].start, shift, FALSE);
        return TRUE;
    }
    case VK_END: {
        int l = line_of(e, e->caret);
        move_to(w, ctrl ? e->len : e->lines[l].start + e->lines[l].len, shift, FALSE);
        return TRUE;
    }
    case VK_DELETE:
        if (e->readonly) return TRUE;
        if (shift) { copy_sel(w); replace_sel(w, L"", 0, TRUE, TRUE); return TRUE; } /* Mayús+Supr = cortar. */
        if (sel_lo(e) == sel_hi(e)) {
            int to = ctrl ? word_right(e, e->caret) : step_right(e, e->caret);
            if (to == e->caret) return TRUE;
            e->anchor = to;
        }
        replace_sel(w, L"", 0, TRUE, TRUE);
        return TRUE;
    case VK_INSERT:
        if (ctrl) copy_sel(w);
        else if (shift) paste(w);
        return TRUE;
    }
    return FALSE;
}

static void key_char(struct wnd *w, WCHAR c) {
    struct edit *e = E(w);
    switch (c) {
    case 1: set_sel(w, 0, e->len); scroll_caret(w); return;                  /* Ctrl+A */
    case 3: copy_sel(w); return;                                             /* Ctrl+C */
    case 22: paste(w); return;                                               /* Ctrl+V */
    case 24: if (!e->readonly) { copy_sel(w); replace_sel(w, L"", 0, TRUE, TRUE); } return; /* Ctrl+X */
    case 26: do_undo(w); return;                                             /* Ctrl+Z */
    }
    if (e->readonly) return;
    if (c == '\b') {
        if (sel_lo(e) == sel_hi(e)) {
            int from = GetKeyState(VK_CONTROL) < 0 ? word_left(e, e->caret) : step_left(e, e->caret);
            if (from == e->caret) return;
            e->anchor = from;
        }
        replace_sel(w, L"", 0, TRUE, TRUE);
        return;
    }
    if (c == '\r' || c == '\n') {
        if (multi(w)) replace_sel(w, L"\r\n", 2, TRUE, TRUE);
        return;
    }
    if (c == '\t') {
        if (multi(w)) replace_sel(w, L"\t", 1, TRUE, TRUE);
        return;
    }
    if (c < 0x20 || c == 0x7f) return;
    replace_sel(w, &c, 1, TRUE, TRUE);
}

/* ---- El control ---- */

static LRESULT CALLBACK edit_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    struct wnd *w = W(h);
    if (w == NULL) return 0;
    struct edit *e = E(w);
    if (e == NULL && msg != WM_NCCREATE && msg != WM_CREATE) {
        if (msg == WM_NCDESTROY) return 0;
        e = alloc(sizeof(*e));
        if (e == NULL) return DefWindowProcW(h, msg, wp, lp);
        w->data = e;
        e->limit = DEFAULT_LIMIT;
        e->lh = MoneFontHeight(NULL);
        e->want_x = -1;
        e->readonly = (w->style & ES_READONLY) != 0;
        e->password = (w->style & ES_PASSWORD) ? '*' : 0;
        reserve(e, 16);
        WCHAR *t = w->text;
        w->text = dup_w(L"");
        layout(w);
        if (t != NULL && t[0]) set_all(w, t);
        release(t);
    }
    switch (msg) {
    case WM_NCCREATE: case WM_CREATE:
        return msg == WM_NCCREATE ? TRUE : 0;
    case WM_PAINT: paint(w); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE:
        layout(w);
        clamp_top(w);
        scroll_caret(w);
        changed_view(w);
        return 0;
    case WM_SETFONT:
        e->font = (HFONT)wp;
        e->lh = MoneFontHeight(e->font);
        layout(w);
        clamp_top(w);
        if (LOWORD(lp)) changed_view(w);
        return 0;
    case WM_GETFONT: return (LRESULT)e->font;
    case WM_SETTEXT: {
        set_all(w, (LPCWSTR)lp);
        notify(w, EN_UPDATE);
        notify(w, EN_CHANGE);
        return TRUE;
    }
    case WM_GETTEXTLENGTH: return e->len;
    case WM_GETTEXT: {
        if (wp == 0 || lp == 0) return 0;
        int n = min(e->len, (int)wp - 1);
        CopyMemory((WCHAR *)lp, e->buf, (size_t)n * sizeof(WCHAR));
        ((WCHAR *)lp)[n] = 0;
        return n;
    }
    case WM_SETFOCUS:
        changed_view(w);
        notify(w, EN_SETFOCUS);
        return 0;
    case WM_KILLFOCUS:
        e->dragging = FALSE;
        changed_view(w);
        notify(w, EN_KILLFOCUS);
        return 0;
    case WM_GETDLGCODE: {
        LRESULT code = DLGC_WANTCHARS | DLGC_HASSETSEL | DLGC_WANTARROWS;
        if (multi(w)) code |= DLGC_WANTALLKEYS;
        return code;
    }
    case WM_KEYDOWN:
        if (key_down(w, (UINT)wp)) return 0;
        break;
    case WM_CHAR:
        key_char(w, (WCHAR)wp);
        return 0;
    case WM_LBUTTONDOWN: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        SetFocus(h);
        if (bar_click(w, x, y)) return 0;
        int p = pos_at(w, x, y);
        move_to(w, p, (wp & MK_SHIFT) != 0, FALSE);
        e->dragging = TRUE;
        SetCapture(h);
        return 0;
    }
    case WM_MOUSEMOVE: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        if (e->drag_bar) { bar_drag(w, x, y); return 0; }
        if (e->dragging && (wp & MK_LBUTTON)) {
            int p = pos_at(w, x, y);
            if (p != e->caret) move_to(w, p, TRUE, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (e->dragging || e->drag_bar) ReleaseCapture();
        e->dragging = FALSE;
        e->drag_bar = 0;
        return 0;
    case WM_MOUSEWHEEL:
        if (multi(w)) scroll_lines(w, (short)HIWORD(wp) > 0 ? -3 : 3);
        return 0;
    case WM_CUT: if (!e->readonly) { copy_sel(w); replace_sel(w, L"", 0, TRUE, FALSE); } return 0;
    case WM_COPY: copy_sel(w); return 0;
    case WM_PASTE: paste(w); return 0;
    case WM_CLEAR: if (!e->readonly) replace_sel(w, L"", 0, TRUE, FALSE); return 0;
    case WM_UNDO: case EM_UNDO: do_undo(w); return e->can_undo;
    case EM_CANUNDO: return e->can_undo;
    case EM_EMPTYUNDOBUFFER: e->can_undo = FALSE; return 0;
    case EM_GETSEL:
        if (wp) *(DWORD *)wp = (DWORD)sel_lo(e);
        if (lp) *(DWORD *)lp = (DWORD)sel_hi(e);
        return MAKELONG(min(sel_lo(e), 0xffff), min(sel_hi(e), 0xffff));
    case EM_SETSEL: {
        int a = (int)wp, b = (int)lp;
        if (a == -1) { a = b = e->caret; }        /* Quitar la selección. */
        else {
            if (a < 0) a = e->len;
            if (b < 0) b = e->len;
        }
        set_sel(w, a, b);
        return 0;
    }
    case EM_SCROLLCARET: scroll_caret(w); changed_view(w); return 0;
    case EM_REPLACESEL: {
        LPCWSTR s = (LPCWSTR)lp;
        if (s == NULL) s = L"";
        replace_sel(w, s, wlen(s), wp != 0, FALSE);
        return 0;
    }
    case EM_GETLINECOUNT: return e->nlines;
    case EM_LINEFROMCHAR: return line_of(e, (int)wp < 0 ? e->caret : min((int)wp, e->len));
    case EM_LINEINDEX: {
        int l = (int)wp < 0 ? line_of(e, e->caret) : (int)wp;
        return l < e->nlines ? e->lines[l].start : -1;
    }
    case EM_LINELENGTH: {
        if ((int)wp < 0) {
            if (sel_lo(e) == sel_hi(e)) { int l = line_of(e, e->caret); return e->lines[l].len; }
            int l0 = line_of(e, sel_lo(e)), l1 = line_of(e, sel_hi(e));
            return (sel_lo(e) - e->lines[l0].start) + (e->lines[l1].start + e->lines[l1].len - sel_hi(e));
        }
        return e->lines[line_of(e, min((int)wp, e->len))].len;
    }
    case EM_GETLINE: {
        if ((int)wp < 0 || (int)wp >= e->nlines || lp == 0) return 0;
        WORD max_n = *(WORD *)lp;
        int n = min((int)max_n, e->lines[wp].len);
        CopyMemory((WCHAR *)lp, e->buf + e->lines[wp].start, (size_t)n * sizeof(WCHAR));
        if (n < max_n) ((WCHAR *)lp)[n] = 0;
        return n;
    }
    case EM_GETFIRSTVISIBLELINE: return multi(w) ? e->top : 0;
    case EM_LINESCROLL:
        if (multi(w)) { scroll_lines(w, (int)lp); scroll_x(w, e->xoff + (int)wp * MoneTextWidth(e->font, L"x", 1)); }
        return TRUE;
    case EM_SCROLL:
        if (!multi(w)) return 0;
        switch (LOWORD(wp)) {
        case SB_LINEUP: scroll_lines(w, -1); break;
        case SB_LINEDOWN: scroll_lines(w, 1); break;
        case SB_PAGEUP: scroll_lines(w, -visible_lines(w)); break;
        case SB_PAGEDOWN: scroll_lines(w, visible_lines(w)); break;
        }
        return MAKELONG(e->top, TRUE);
    case EM_GETMODIFY: return e->modified;
    case EM_SETMODIFY: e->modified = wp != 0; return 0;
    case EM_SETLIMITTEXT:
        e->limit = wp == 0 ? MAX_LIMIT : (int)min(wp, (WPARAM)MAX_LIMIT);
        return 0;
    case EM_GETLIMITTEXT: return e->limit;
    case EM_SETREADONLY:
        e->readonly = wp != 0;
        if (e->readonly) w->style |= ES_READONLY; else w->style &= ~ES_READONLY;
        changed_view(w);
        return TRUE;
    case EM_SETMARGINS:
        if (wp & EC_LEFTMARGIN) e->margin_l = max((short)LOWORD(lp), 0);
        if (wp & EC_RIGHTMARGIN) e->margin_r = max((short)HIWORD(lp), 0);
        layout(w);
        changed_view(w);
        return 0;
    case EM_GETMARGINS: return MAKELONG(e->margin_l, e->margin_r);
    case EM_SETPASSWORDCHAR:
        e->password = (WCHAR)wp;
        layout(w);
        changed_view(w);
        return 0;
    case EM_GETPASSWORDCHAR: return e->password;
    case EM_POSFROMCHAR: {
        if ((int)wp < 0 || (int)wp > e->len) return -1;
        POINT p = pos_xy(w, (int)wp);
        return MAKELONG(p.x, p.y);
    }
    case EM_CHARFROMPOS: {
        int p = pos_at(w, (short)LOWORD(lp), (short)HIWORD(lp));
        return MAKELONG(p, line_of(e, p));
    }
    case EM_GETRECT:
        if (lp) *(RECT *)lp = text_rect(w);
        return 0;
    case EM_FMTLINES: return wp != 0;
    case EM_GETHANDLE: return 0;
    case WM_NCDESTROY:
        release(e->buf);
        release(e->lines);
        release(e->undo);
        release(e);
        w->data = NULL;
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void edit_init(void) {
    register_builtin(L"Edit", edit_proc, CTRL_EDIT);
}
