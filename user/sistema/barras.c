/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Barras de la comctl32.dll de MONE: la barra de herramientas
 * (ToolbarWindow32, botones con imagen y texto), la barra "rebar"
 * (ReBarWindow32, que acomoda otras barras en bandas) y la casilla con
 * lista desplegable y texto editable (ComboBoxEx32), como la de la ruta
 * de un administrador de archivos. */
#include "comctl32_int.h"

BOOL imagelist_draw_gray(HIMAGELIST h, int i, HDC dc, int x, int y);

#define C_BAR      RGB(0xf6, 0xf7, 0xf9)
#define C_LINE     RGB(0xd9, 0xdd, 0xe3)
#define C_HOT      RGB(0xe4, 0xe9, 0xf2)
#define C_DOWN     RGB(0xcf, 0xd9, 0xea)
#define C_CHECKED  RGB(0xd8, 0xe3, 0xf6)
#define C_TEXT     RGB(0x1d, 0x23, 0x2c)
#define C_GRAYTEXT RGB(0x9a, 0xa1, 0xab)

/* ======================= Barra de herramientas ======================= */

#define MAX_BUTTONS 256
#define MAX_STRINGS 256

struct button {
    int bitmap, cmd;
    BYTE state, style;
    DWORD_PTR data;
    WCHAR *text;          /* Texto propio del botón (o NULL). */
    INT_PTR string;       /* Índice en la lista de textos (TB_ADDSTRING), o -1. */
    RECT r;
    int cx;               /* Ancho pedido (TBIF_SIZE), 0 = automático. */
};

struct toolbar {
    HWND h, notify;
    struct button b[MAX_BUTTONS];
    int n;
    HIMAGELIST il, il_disabled, il_hot, own_il;
    int bmw, bmh;         /* Tamaño de las imágenes. */
    int bw, bh;           /* Tamaño pedido de los botones (0 = automático). */
    WCHAR *strings[MAX_STRINGS];
    int nstrings;
    DWORD exstyle;
    int pressed;          /* Botón apretado con el mouse, o -1. */
    BOOL pressed_in;
    int rows;
    HFONT font;
    int indent;
    int max_text_rows;
};

static struct toolbar *TB(HWND h) { return (struct toolbar *)GetWindowLongPtrW(h, 0); }
static DWORD tb_style(struct toolbar *t) { return (DWORD)GetWindowLongW(t->h, GWL_STYLE); }
static BOOL tb_list(struct toolbar *t) { return (tb_style(t) & TBSTYLE_LIST) != 0; }

static LPCWSTR button_text(struct toolbar *t, struct button *b) {
    if (t->max_text_rows == 0) return NULL;
    if (b->text != NULL) return b->text;
    if (b->string >= 0 && b->string < t->nstrings) return t->strings[b->string];
    return NULL;
}

static int text_rows_h(struct toolbar *t) {
    for (int i = 0; i < t->n; i++) {
        LPCWSTR s = button_text(t, &t->b[i]);
        if (s != NULL && s[0]) return MoneFontHeight(t->font) + 2;
    }
    return 0;
}

/* Calcula el lugar de cada botón; devuelve el alto total. width: ancho
 * para partir en filas (TBSTYLE_WRAPABLE), o 0 para una fila. */
static int tb_layout(struct toolbar *t, int width) {
    int th = tb_list(t) ? 0 : text_rows_h(t);
    int fh = MoneFontHeight(t->font);
    int bh = t->bh > 0 ? t->bh : t->bmh + 7 + th;
    if (tb_list(t) && fh + 6 > bh) bh = fh + 6;
    int x = t->indent, y = (tb_style(t) & CCS_NODIVIDER) ? 0 : 2, rows = 1;
    BOOL wrap = width > 0 && (tb_style(t) & TBSTYLE_WRAPABLE);
    for (int i = 0; i < t->n; i++) {
        struct button *b = &t->b[i];
        if (b->state & TBSTATE_HIDDEN) { SetRectEmpty(&b->r); continue; }
        int w;
        if (b->style & BTNS_SEP) {
            w = b->bitmap > 0 ? b->bitmap : 8;
        } else {
            LPCWSTR s = button_text(t, b);
            int tw = s != NULL && s[0] ? MoneTextWidth(t->font, s, -1) : 0;
            if (tb_list(t)) w = t->bmw + 8 + (tw ? tw + 8 : 0);
            else w = (tw + 12 > t->bmw + 8) ? tw + 12 : t->bmw + 8;
            if (t->bw > w && !(b->style & BTNS_AUTOSIZE)) w = t->bw;
            if (b->cx > 0) w = b->cx;
            if (b->style & BTNS_DROPDOWN) w += 12;
        }
        if (wrap && x > t->indent && x + w > width) {
            x = t->indent;
            y += bh;
            rows++;
        }
        SetRect(&b->r, x, y, x + w, y + bh);
        x += w;
        if (b->state & TBSTATE_WRAP) { x = t->indent; y += bh; rows++; }
    }
    t->rows = rows;
    return y + bh + 2;
}

static void tb_redraw(struct toolbar *t) { InvalidateRect(t->h, NULL, TRUE); }

static void tb_autosize(struct toolbar *t) {
    DWORD st = tb_style(t);
    HWND parent = GetParent(t->h);
    RECT pr = { 0, 0, 0, 0 };
    if (parent != NULL) GetClientRect(parent, &pr);
    RECT me;
    GetClientRect(t->h, &me);
    int width = (st & CCS_NORESIZE) ? me.right : pr.right;
    int hh = tb_layout(t, width);
    if (st & CCS_NORESIZE) { tb_redraw(t); return; }
    if (st & CCS_NOPARENTALIGN) {
        RECT wr;
        GetWindowRect(t->h, &wr);
        POINT p = { wr.left, wr.top };
        if (parent != NULL) ScreenToClient(parent, &p);
        MoveWindow(t->h, p.x, p.y, width, hh, TRUE);
    } else {
        int y = (st & CCS_BOTTOM) == CCS_BOTTOM ? pr.bottom - hh : 0;
        MoveWindow(t->h, 0, y, width, hh, TRUE);
    }
    tb_redraw(t);
}

static int tb_index(struct toolbar *t, int cmd) {
    for (int i = 0; i < t->n; i++) if (t->b[i].cmd == cmd && !(t->b[i].style & BTNS_SEP)) return i;
    return -1;
}

static void free_button(struct button *b) { cc_free(b->text); b->text = NULL; }

static BOOL tb_insert(struct toolbar *t, int at, const TBBUTTON *src, int size, BOOL ansi) {
    if (t->n >= MAX_BUTTONS || src == NULL) return FALSE;
    if (at < 0 || at > t->n) at = t->n;
    MoveMemory(&t->b[at + 1], &t->b[at], (size_t)(t->n - at) * sizeof(struct button));
    struct button *b = &t->b[at];
    ZeroMemory(b, sizeof(*b));
    b->bitmap = src->iBitmap;
    b->cmd = src->idCommand;
    b->state = src->fsState;
    b->style = src->fsStyle;
    b->data = size >= (int)sizeof(TBBUTTON) ? src->dwData : 0;
    b->string = -1;
    INT_PTR s = size >= (int)sizeof(TBBUTTON) ? src->iString : 0;
    if (s != 0 && s != -1) {
        if (IS_INTRESOURCE(s)) b->string = s;
        else b->text = ansi ? cc_dup_a((LPCSTR)s) : cc_dup((LPCWSTR)s);
    }
    t->n++;
    return TRUE;
}

static int add_string(struct toolbar *t, HINSTANCE inst, LPARAM lp, BOOL ansi) {
    int first = t->nstrings;
    if (inst != NULL && IS_INTRESOURCE(lp)) {
        WCHAR buf[256];
        if (LoadStringW(inst, (UINT)lp, buf, 256) > 0 && t->nstrings < MAX_STRINGS) {
            /* Varias cadenas separadas por el primer carácter. */
            WCHAR sep = buf[lstrlenW(buf) - 1];
            WCHAR *p = buf;
            while (*p && t->nstrings < MAX_STRINGS) {
                WCHAR *e = p;
                while (*e && *e != sep) e++;
                WCHAR save = *e;
                *e = 0;
                t->strings[t->nstrings++] = cc_dup(p);
                if (!save) break;
                p = e + 1;
            }
        }
        return first;
    }
    if (lp == 0) return -1;
    /* Lista de cadenas terminadas en 0, y un 0 al final. */
    if (ansi) {
        const char *p = (const char *)lp;
        while (*p && t->nstrings < MAX_STRINGS) {
            t->strings[t->nstrings++] = cc_dup_a(p);
            while (*p) p++;
            p++;
        }
    } else {
        const WCHAR *p = (const WCHAR *)lp;
        while (*p && t->nstrings < MAX_STRINGS) {
            t->strings[t->nstrings++] = cc_dup(p);
            while (*p) p++;
            p++;
        }
    }
    return first;
}

static int add_bitmap(struct toolbar *t, int n, const TBADDBITMAP *ab) {
    if (ab == NULL) return -1;
    if (t->il == NULL) {
        t->own_il = ImageList_Create(t->bmw, t->bmh, ILC_COLOR32 | ILC_MASK, 16, 16);
        t->il = t->own_il;
    }
    if (t->il == NULL) return -1;
    if (ab->hInst == HINST_COMMCTRL) return imagelist_add_builtin(t->il, ab->nID);
    HBITMAP bmp = ab->hInst == NULL ? (HBITMAP)ab->nID : LoadBitmapW(ab->hInst, MAKEINTRESOURCEW(ab->nID));
    if (bmp == NULL) return -1;
    int first = ImageList_AddMasked(t->il, bmp, RGB(192, 192, 192));
    if (ab->hInst != NULL) DeleteObject(bmp);
    (void)n;
    return first;
}

static void tb_paint(struct toolbar *t) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(t->h, &ps);
    RECT r;
    GetClientRect(t->h, &r);
    /* En una rebar se ve su fondo; si no, el propio. */
    cc_fill(dc, r.left, r.top, r.right, r.bottom, C_BAR);
    if (!(tb_style(t) & CCS_NODIVIDER)) cc_fill(dc, r.left, r.top, r.right, r.top + 1, C_LINE);
    if (t->font) SelectObject(dc, t->font);
    SetBkMode(dc, TRANSPARENT);
    for (int i = 0; i < t->n; i++) {
        struct button *b = &t->b[i];
        if (IsRectEmpty(&b->r)) continue;
        if (b->style & BTNS_SEP) {
            int cx = (b->r.left + b->r.right) / 2;
            cc_fill(dc, cx, b->r.top + 4, cx + 1, b->r.bottom - 4, C_LINE);
            continue;
        }
        BOOL enabled = (b->state & TBSTATE_ENABLED) != 0;
        BOOL down = (b->state & TBSTATE_PRESSED) || (t->pressed == i && t->pressed_in);
        RECT br = b->r;
        InflateRect(&br, -1, -1);
        if (down) cc_fill(dc, br.left, br.top, br.right, br.bottom, C_DOWN);
        else if (b->state & TBSTATE_CHECKED) cc_fill(dc, br.left, br.top, br.right, br.bottom, C_CHECKED);
        LPCWSTR s = button_text(t, b);
        int img_x, img_y;
        if (tb_list(t)) {
            img_x = b->r.left + 4;
            img_y = b->r.top + (b->r.bottom - b->r.top - t->bmh) / 2;
        } else {
            img_x = b->r.left + (b->r.right - b->r.left - (b->style & BTNS_DROPDOWN ? 12 : 0) - t->bmw) / 2;
            img_y = b->r.top + 3;
        }
        if (down) { img_x++; img_y++; }
        if (t->il != NULL && b->bitmap >= 0) {
            if (enabled) ImageList_Draw(t->il, b->bitmap, dc, img_x, img_y, ILD_TRANSPARENT);
            else if (t->il_disabled != NULL) ImageList_Draw(t->il_disabled, b->bitmap, dc, img_x, img_y, ILD_TRANSPARENT);
            else imagelist_draw_gray(t->il, b->bitmap, dc, img_x, img_y);
        }
        if (s != NULL && s[0]) {
            SetTextColor(dc, enabled ? C_TEXT : C_GRAYTEXT);
            RECT tr;
            if (tb_list(t)) SetRect(&tr, img_x + t->bmw + 4, b->r.top, b->r.right - 2, b->r.bottom);
            else SetRect(&tr, b->r.left + 2, img_y + t->bmh + 2, b->r.right - 2, b->r.bottom);
            DrawTextW(dc, s, -1, &tr, (tb_list(t) ? DT_LEFT | DT_VCENTER : DT_CENTER | DT_TOP) | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
        if (b->style & BTNS_DROPDOWN) {
            int ax = b->r.right - 9, ay = (b->r.top + b->r.bottom) / 2 - 1;
            for (int k = 0; k < 3; k++) cc_fill(dc, ax + k, ay + k, ax + 5 - k, ay + k + 1, enabled ? C_TEXT : C_GRAYTEXT);
        }
    }
    EndPaint(t->h, &ps);
}

static int tb_hit(struct toolbar *t, int x, int y) {
    POINT p = { x, y };
    for (int i = 0; i < t->n; i++) {
        if (!(t->b[i].style & BTNS_SEP) && PtInRect(&t->b[i].r, p)) return i;
    }
    return -1;
}

static void tb_click(struct toolbar *t, int i) {
    struct button *b = &t->b[i];
    if (b->style & BTNS_CHECK) {
        if ((b->style & BTNS_GROUP) == BTNS_GROUP) {
            for (int k = i - 1; k >= 0 && (t->b[k].style & BTNS_GROUP) == BTNS_GROUP; k--) t->b[k].state &= ~TBSTATE_CHECKED;
            for (int k = i + 1; k < t->n && (t->b[k].style & BTNS_GROUP) == BTNS_GROUP; k++) t->b[k].state &= ~TBSTATE_CHECKED;
            b->state |= TBSTATE_CHECKED;
        } else {
            b->state ^= TBSTATE_CHECKED;
        }
    }
    tb_redraw(t);
    HWND to = t->notify != NULL ? t->notify : GetParent(t->h);
    SendMessageW(to, WM_COMMAND, MAKEWPARAM(b->cmd, BN_CLICKED), (LPARAM)t->h);
}

static LRESULT tb_buttoninfo(struct toolbar *t, UINT msg, WPARAM wp, TBBUTTONINFOW *bi) {
    if (bi == NULL) return -1;
    int i = (bi->dwMask & TBIF_BYINDEX) ? (int)wp : tb_index(t, (int)wp);
    if (i < 0 || i >= t->n) return -1;
    struct button *b = &t->b[i];
    if (msg == TB_GETBUTTONINFOW) {
        if (bi->dwMask & TBIF_COMMAND) bi->idCommand = b->cmd;
        if (bi->dwMask & TBIF_IMAGE) bi->iImage = b->bitmap;
        if (bi->dwMask & TBIF_LPARAM) bi->lParam = b->data;
        if (bi->dwMask & TBIF_STATE) bi->fsState = b->state;
        if (bi->dwMask & TBIF_STYLE) bi->fsStyle = b->style;
        if (bi->dwMask & TBIF_SIZE) bi->cx = (WORD)(b->r.right - b->r.left);
        if ((bi->dwMask & TBIF_TEXT) && bi->pszText != NULL && bi->cchText > 0) {
            LPCWSTR s = button_text(t, b);
            lstrcpynW(bi->pszText, s != NULL ? s : L"", bi->cchText);
        }
        return i;
    }
    if (bi->dwMask & TBIF_COMMAND) b->cmd = bi->idCommand;
    if (bi->dwMask & TBIF_IMAGE) b->bitmap = bi->iImage;
    if (bi->dwMask & TBIF_LPARAM) b->data = bi->lParam;
    if (bi->dwMask & TBIF_STATE) b->state = bi->fsState;
    if (bi->dwMask & TBIF_STYLE) b->style = bi->fsStyle;
    if (bi->dwMask & TBIF_SIZE) b->cx = bi->cx;
    if (bi->dwMask & TBIF_TEXT) { cc_free(b->text); b->text = cc_dup(bi->pszText); b->string = -1; }
    tb_layout(t, 0);
    tb_redraw(t);
    return TRUE;
}

static LRESULT CALLBACK toolbar_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    struct toolbar *t = TB(h);
    if (t == NULL) {
        if (msg == WM_NCCREATE) {
            t = cc_alloc(sizeof(*t));
            if (t == NULL) return FALSE;
            t->h = h;
            t->bmw = 16;
            t->bmh = 15;
            t->pressed = -1;
            t->max_text_rows = 1;
            t->font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
            const CREATESTRUCTW *cs = (const CREATESTRUCTW *)lp;
            t->notify = cs != NULL ? cs->hwndParent : NULL;
            SetWindowLongPtrW(h, 0, (LONG_PTR)t);
            return TRUE;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }
    switch (msg) {
    case WM_NCDESTROY:
        for (int i = 0; i < t->n; i++) free_button(&t->b[i]);
        for (int i = 0; i < t->nstrings; i++) cc_free(t->strings[i]);
        if (t->own_il) ImageList_Destroy(t->own_il);
        SetWindowLongPtrW(h, 0, 0);
        cc_free(t);
        return 0;
    case WM_PAINT: tb_paint(t); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: {
        RECT r;
        GetClientRect(h, &r);
        tb_layout(t, r.right);
        tb_redraw(t);
        return 0;
    }
    case WM_SETFONT: t->font = wp ? (HFONT)wp : (HFONT)GetStockObject(DEFAULT_GUI_FONT); if (lp) tb_redraw(t); return 0;
    case WM_GETFONT: return (LRESULT)t->font;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        int i = tb_hit(t, (short)LOWORD(lp), (short)HIWORD(lp));
        if (i < 0 || !(t->b[i].state & TBSTATE_ENABLED)) return 0;
        if (t->b[i].style & BTNS_DROPDOWN) {
            NMTOOLBARW nm;
            ZeroMemory(&nm, sizeof(nm));
            nm.iItem = t->b[i].cmd;
            nm.rcButton = t->b[i].r;
            t->b[i].state |= TBSTATE_PRESSED;
            tb_redraw(t);
            UpdateWindow(h);
            cc_notify(h, TBN_DROPDOWN, &nm.hdr);
            if (i < t->n) t->b[i].state &= ~TBSTATE_PRESSED;
            tb_redraw(t);
            return 0;
        }
        t->pressed = i;
        t->pressed_in = TRUE;
        SetCapture(h);
        tb_redraw(t);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (t->pressed >= 0) {
            BOOL in = tb_hit(t, (short)LOWORD(lp), (short)HIWORD(lp)) == t->pressed;
            if (in != t->pressed_in) { t->pressed_in = in; tb_redraw(t); }
        }
        return 0;
    case WM_LBUTTONUP: {
        int i = t->pressed;
        BOOL in = t->pressed_in;
        t->pressed = -1;
        if (GetCapture() == h) ReleaseCapture();
        tb_redraw(t);
        if (i >= 0 && i < t->n && in && (t->b[i].state & TBSTATE_ENABLED)) tb_click(t, i);
        return 0;
    }
    case WM_RBUTTONUP: {
        NMMOUSE nm;
        ZeroMemory(&nm, sizeof(nm));
        nm.pt.x = (short)LOWORD(lp);
        nm.pt.y = (short)HIWORD(lp);
        int i = tb_hit(t, nm.pt.x, nm.pt.y);
        nm.dwItemSpec = i >= 0 ? (DWORD_PTR)t->b[i].cmd : (DWORD_PTR)-1;
        if (!cc_notify(h, NM_RCLICK, &nm.hdr)) return DefWindowProcW(h, msg, wp, lp);
        return 0;
    }

    case CCM_SETUNICODEFORMAT: return TRUE;
    case CCM_GETUNICODEFORMAT: return TRUE;
    case CCM_SETVERSION: case CCM_GETVERSION: return 6;
    case TB_BUTTONSTRUCTSIZE: return 0;
    case TB_SETIMAGELIST: {
        HIMAGELIST old = t->il;
        t->il = (HIMAGELIST)lp;
        if (t->il != NULL) ImageList_GetIconSize(t->il, &t->bmw, &t->bmh);
        tb_layout(t, 0);
        tb_redraw(t);
        return (LRESULT)old;
    }
    case TB_GETIMAGELIST: return (LRESULT)t->il;
    case TB_SETDISABLEDIMAGELIST: { HIMAGELIST o = t->il_disabled; t->il_disabled = (HIMAGELIST)lp; return (LRESULT)o; }
    case TB_GETDISABLEDIMAGELIST: return (LRESULT)t->il_disabled;
    case TB_SETHOTIMAGELIST: { HIMAGELIST o = t->il_hot; t->il_hot = (HIMAGELIST)lp; return (LRESULT)o; }
    case TB_GETHOTIMAGELIST: return (LRESULT)t->il_hot;
    case TB_SETBITMAPSIZE:
        if (LOWORD(lp) > 0 && HIWORD(lp) > 0) { t->bmw = LOWORD(lp); t->bmh = HIWORD(lp); }
        return TRUE;
    case TB_GETBITMAPFLAGS: return 0;
    case TB_SETBUTTONSIZE:
        t->bw = LOWORD(lp);
        t->bh = HIWORD(lp);
        tb_layout(t, 0);
        return TRUE;
    case TB_SETBUTTONWIDTH: return TRUE;
    case TB_GETBUTTONSIZE: {
        tb_layout(t, 0);
        for (int i = 0; i < t->n; i++) {
            if (!(t->b[i].style & BTNS_SEP) && !IsRectEmpty(&t->b[i].r)) {
                return MAKELONG(t->b[i].r.right - t->b[i].r.left, t->b[i].r.bottom - t->b[i].r.top);
            }
        }
        return MAKELONG(t->bmw + 8, t->bmh + 7);
    }
    case TB_ADDBITMAP: return add_bitmap(t, (int)wp, (const TBADDBITMAP *)lp);
    case TB_LOADIMAGES: {
        TBADDBITMAP ab = { (HINSTANCE)lp, (UINT_PTR)wp };
        return add_bitmap(t, 0, &ab);
    }
    case TB_ADDSTRINGW: return add_string(t, (HINSTANCE)wp, lp, FALSE);
    case TB_ADDSTRINGA: return add_string(t, (HINSTANCE)wp, lp, TRUE);
    case TB_ADDBUTTONSW: case TB_ADDBUTTONSA: {
        const TBBUTTON *bs = (const TBBUTTON *)lp;
        for (int i = 0; bs != NULL && i < (int)wp; i++) tb_insert(t, -1, &bs[i], sizeof(TBBUTTON), msg == TB_ADDBUTTONSA);
        tb_layout(t, 0);
        tb_redraw(t);
        return TRUE;
    }
    case TB_INSERTBUTTONW: case TB_INSERTBUTTONA: {
        BOOL ok = tb_insert(t, (int)wp, (const TBBUTTON *)lp, sizeof(TBBUTTON), msg == TB_INSERTBUTTONA);
        tb_layout(t, 0);
        tb_redraw(t);
        return ok;
    }
    case TB_DELETEBUTTON: {
        int i = (int)wp;
        if (i < 0 || i >= t->n) return FALSE;
        free_button(&t->b[i]);
        MoveMemory(&t->b[i], &t->b[i + 1], (size_t)(t->n - i - 1) * sizeof(struct button));
        t->n--;
        tb_layout(t, 0);
        tb_redraw(t);
        return TRUE;
    }
    case TB_BUTTONCOUNT: return t->n;
    case TB_GETBUTTON: {
        TBBUTTON *out = (TBBUTTON *)lp;
        int i = (int)wp;
        if (out == NULL || i < 0 || i >= t->n) return FALSE;
        ZeroMemory(out, sizeof(*out));
        out->iBitmap = t->b[i].bitmap;
        out->idCommand = t->b[i].cmd;
        out->fsState = t->b[i].state;
        out->fsStyle = t->b[i].style;
        out->dwData = t->b[i].data;
        out->iString = t->b[i].text != NULL ? (INT_PTR)t->b[i].text : t->b[i].string;
        return TRUE;
    }
    case TB_COMMANDTOINDEX: return tb_index(t, (int)wp);
    case TB_AUTOSIZE: tb_autosize(t); return 0;
    case TB_GETMAXSIZE: {
        SIZE *s = (SIZE *)lp;
        if (s == NULL) return FALSE;
        tb_layout(t, 0);
        s->cx = 0;
        s->cy = 0;
        for (int i = 0; i < t->n; i++) {
            if (IsRectEmpty(&t->b[i].r)) continue;
            if (t->b[i].r.right > s->cx) s->cx = t->b[i].r.right;
            if (t->b[i].r.bottom > s->cy) s->cy = t->b[i].r.bottom;
        }
        return TRUE;
    }
    case TB_GETITEMRECT: {
        RECT *r = (RECT *)lp;
        if (r == NULL || (int)wp < 0 || (int)wp >= t->n) return FALSE;
        *r = t->b[wp].r;
        return TRUE;
    }
    case TB_GETRECT: {
        int i = tb_index(t, (int)wp);
        RECT *r = (RECT *)lp;
        if (r == NULL || i < 0) return FALSE;
        *r = t->b[i].r;
        return TRUE;
    }
    case TB_ENABLEBUTTON: case TB_CHECKBUTTON: case TB_PRESSBUTTON: case TB_HIDEBUTTON: case TB_INDETERMINATE:
    case TB_MARKBUTTON: {
        int i = tb_index(t, (int)wp);
        if (i < 0) return FALSE;
        BYTE flag = msg == TB_ENABLEBUTTON ? TBSTATE_ENABLED : msg == TB_CHECKBUTTON ? TBSTATE_CHECKED
                  : msg == TB_PRESSBUTTON ? TBSTATE_PRESSED : msg == TB_HIDEBUTTON ? TBSTATE_HIDDEN
                  : msg == TB_INDETERMINATE ? TBSTATE_INDETERMINATE : TBSTATE_MARKED;
        BYTE old = t->b[i].state;
        if (LOWORD(lp)) t->b[i].state |= flag; else t->b[i].state &= ~flag;
        if (old != t->b[i].state) {
            if (msg == TB_HIDEBUTTON) tb_layout(t, 0);
            tb_redraw(t);
        }
        return TRUE;
    }
    case TB_ISBUTTONENABLED: case TB_ISBUTTONCHECKED: case TB_ISBUTTONPRESSED: case TB_ISBUTTONHIDDEN: {
        int i = tb_index(t, (int)wp);
        if (i < 0) return -1;
        BYTE flag = msg == TB_ISBUTTONENABLED ? TBSTATE_ENABLED : msg == TB_ISBUTTONCHECKED ? TBSTATE_CHECKED
                  : msg == TB_ISBUTTONPRESSED ? TBSTATE_PRESSED : TBSTATE_HIDDEN;
        return (t->b[i].state & flag) != 0;
    }
    case TB_GETSTATE: { int i = tb_index(t, (int)wp); return i < 0 ? -1 : t->b[i].state; }
    case TB_SETSTATE: {
        int i = tb_index(t, (int)wp);
        if (i < 0) return FALSE;
        t->b[i].state = (BYTE)LOWORD(lp);
        tb_layout(t, 0);
        tb_redraw(t);
        return TRUE;
    }
    case TB_SETCMDID: if ((int)wp < 0 || (int)wp >= t->n) return FALSE; t->b[wp].cmd = (int)lp; return TRUE;
    case TB_GETBUTTONINFOW: case TB_SETBUTTONINFOW: return tb_buttoninfo(t, msg, wp, (TBBUTTONINFOW *)lp);
    case TB_GETBUTTONTEXTW: {
        int i = tb_index(t, (int)wp);
        if (i < 0) return -1;
        LPCWSTR s = button_text(t, &t->b[i]);
        if (s == NULL) s = L"";
        if (lp) lstrcpyW((LPWSTR)lp, s);
        return lstrlenW(s);
    }
    case TB_SETEXTENDEDSTYLE: { DWORD o = t->exstyle; t->exstyle = (DWORD)lp; return o; }
    case TB_GETEXTENDEDSTYLE: return t->exstyle;
    case TB_SETSTYLE: SetWindowLongW(h, GWL_STYLE, (LONG)lp); tb_layout(t, 0); tb_redraw(t); return 0;
    case TB_GETSTYLE: return tb_style(t);
    case TB_GETROWS: return t->rows;
    case TB_SETROWS: return 0;
    case TB_SETMAXTEXTROWS: t->max_text_rows = (int)wp; tb_layout(t, 0); tb_redraw(t); return TRUE;
    case TB_SETINDENT: t->indent = (int)wp; tb_layout(t, 0); tb_redraw(t); return TRUE;
    case TB_SETPARENT: { HWND o = t->notify; t->notify = (HWND)wp; return (LRESULT)o; }
    case TB_GETTOOLTIPS: return 0;
    case TB_SETTOOLTIPS: return 0;
    case TB_HITTEST: {
        POINT *p = (POINT *)lp;
        if (p == NULL) return -1;
        int i = tb_hit(t, p->x, p->y);
        return i;
    }
    case TB_GETHOTITEM: return -1;
    case TB_SETHOTITEM: case TB_SETHOTITEM2: return -1;
    case TB_SETDRAWTEXTFLAGS: return 0;
    case TB_GETPADDING: return MAKELONG(7, 6);
    case TB_SETPADDING: return MAKELONG(7, 6);
    case TB_GETTEXTROWS: return t->max_text_rows;
    case TB_SETANCHORHIGHLIGHT: return 0;
    case TB_CUSTOMIZE: case TB_SAVERESTOREW: case TB_SAVERESTOREA: return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

HWND WINAPI CreateToolbarEx(HWND parent, DWORD style, UINT id, int nbitmaps, HINSTANCE bminst, UINT_PTR bmid,
                            LPCTBBUTTON buttons, int nbuttons, int dxb, int dyb, int dxbm, int dybm, UINT size) {
    HWND h = CreateWindowExW(0, TOOLBARCLASSNAMEW, NULL, style, 0, 0, 100, 30, parent, (HMENU)(UINT_PTR)id,
                             comctl_self, NULL);
    if (h == NULL) return NULL;
    SendMessageW(h, TB_BUTTONSTRUCTSIZE, size, 0);
    if (dxbm > 0 && dybm > 0) SendMessageW(h, TB_SETBITMAPSIZE, 0, MAKELONG(dxbm, dybm));
    if (dxb > 0 && dyb > 0) SendMessageW(h, TB_SETBUTTONSIZE, 0, MAKELONG(dxb, dyb));
    if (nbitmaps > 0) {
        TBADDBITMAP ab = { bminst, bmid };
        SendMessageW(h, TB_ADDBITMAP, (WPARAM)nbitmaps, (LPARAM)&ab);
    }
    if (buttons != NULL && nbuttons > 0) {
        for (int i = 0; i < nbuttons; i++) {
            const TBBUTTON *b = (const TBBUTTON *)((const BYTE *)buttons + (size_t)i * (size ? size : sizeof(TBBUTTON)));
            struct toolbar *t = TB(h);
            if (t != NULL) tb_insert(t, -1, b, (int)(size ? size : sizeof(TBBUTTON)), FALSE);
        }
        struct toolbar *t = TB(h);
        if (t != NULL) tb_layout(t, 0);
    }
    SendMessageW(h, TB_AUTOSIZE, 0, 0);
    return h;
}

/* ================================ Rebar ================================ */

#define MAX_BANDS 16

struct band {
    UINT style;
    HWND child;
    int min_cx, min_cy, cy_child, cx;
    WCHAR *text;
    COLORREF fg, bg;
    LPARAM lp;
    UINT id;
    RECT r;
};

struct rebar {
    HWND h;
    struct band b[MAX_BANDS];
    int n;
    int height;
    BOOL in_size;
};

static struct rebar *RB(HWND h) { return (struct rebar *)GetWindowLongPtrW(h, 0); }

static int rb_height(struct rebar *r) {
    int hh = 0;
    for (int i = 0; i < r->n; i++) {
        if (r->b[i].style & RBBS_HIDDEN) continue;
        int c = r->b[i].min_cy > r->b[i].cy_child ? r->b[i].min_cy : r->b[i].cy_child;
        if (c + 4 > hh) hh = c + 4;
    }
    return hh;
}

/* Las bandas en una fila: cada una con su ancho y la última hasta el final. */
static void rb_layout(struct rebar *r) {
    RECT cr;
    GetClientRect(r->h, &cr);
    int x = 0, hh = rb_height(r);
    int last = -1;
    for (int i = 0; i < r->n; i++) if (!(r->b[i].style & RBBS_HIDDEN)) last = i;
    for (int i = 0; i < r->n; i++) {
        struct band *b = &r->b[i];
        if (b->style & RBBS_HIDDEN) { SetRectEmpty(&b->r); if (b->child) ShowWindow(b->child, SW_HIDE); continue; }
        int w = b->cx > b->min_cx ? b->cx : b->min_cx;
        if (i == last || x + w > cr.right) w = cr.right - x;
        if (w < b->min_cx) w = b->min_cx;
        SetRect(&b->r, x, 0, x + w, hh);
        int gap = (b->style & RBBS_NOGRIPPER) ? 2 : 8;
        if (b->child != NULL) {
            int ch = b->min_cy > b->cy_child ? b->min_cy : b->cy_child;
            int cw = w - gap - 4;
            if (cw < 0) cw = 0;
            MoveWindow(b->child, x + gap, (hh - ch) / 2, cw, ch, TRUE);
        }
        x += w;
    }
}

static void rb_fit(struct rebar *r) {
    if (r->in_size) return;
    r->in_size = TRUE;
    int hh = rb_height(r);
    RECT wr;
    GetWindowRect(r->h, &wr);
    HWND parent = GetParent(r->h);
    POINT p = { wr.left, wr.top };
    if (parent != NULL) ScreenToClient(parent, &p);
    if (wr.bottom - wr.top != hh) {
        MoveWindow(r->h, p.x, p.y, wr.right - wr.left, hh, TRUE);
        NMHDR nm;
        cc_notify(r->h, RBN_HEIGHTCHANGE, &nm);
    }
    rb_layout(r);
    r->in_size = FALSE;
    InvalidateRect(r->h, NULL, TRUE);
}

static BOOL rb_set(struct rebar *r, int i, const REBARBANDINFOW *bi, BOOL ansi) {
    if (bi == NULL || i < 0 || i >= r->n) return FALSE;
    struct band *b = &r->b[i];
    UINT m = bi->fMask;
    if (m & RBBIM_STYLE) b->style = bi->fStyle;
    if (m & RBBIM_COLORS) { b->fg = bi->clrFore; b->bg = bi->clrBack; }
    if (m & RBBIM_TEXT) { cc_free(b->text); b->text = ansi ? cc_dup_a((LPCSTR)bi->lpText) : cc_dup(bi->lpText); }
    if (m & RBBIM_CHILD) {
        b->child = bi->hwndChild;
        if (b->child != NULL) {
            SetParent(b->child, r->h);
            ShowWindow(b->child, SW_SHOW);
        }
    }
    if (m & RBBIM_CHILDSIZE) {
        b->min_cx = (int)bi->cxMinChild;
        b->min_cy = (int)bi->cyMinChild;
        if (bi->cbSize >= REBARBANDINFOW_V6_SIZE) b->cy_child = (int)bi->cyChild;
    }
    if (m & RBBIM_SIZE) b->cx = (int)bi->cx;
    if (m & RBBIM_LPARAM) b->lp = bi->lParam;
    if (m & RBBIM_ID) b->id = bi->wID;
    return TRUE;
}

static LRESULT CALLBACK rebar_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    struct rebar *r = RB(h);
    if (r == NULL) {
        if (msg == WM_NCCREATE) {
            r = cc_alloc(sizeof(*r));
            if (r == NULL) return FALSE;
            r->h = h;
            SetWindowLongPtrW(h, 0, (LONG_PTR)r);
            return TRUE;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }
    switch (msg) {
    case WM_NCDESTROY:
        for (int i = 0; i < r->n; i++) cc_free(r->b[i].text);
        SetWindowLongPtrW(h, 0, 0);
        cc_free(r);
        return 0;
    case WM_SIZE: rb_fit(r); return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT cr;
        GetClientRect(h, &cr);
        cc_fill(dc, cr.left, cr.top, cr.right, cr.bottom, C_BAR);
        cc_fill(dc, cr.left, cr.bottom - 1, cr.right, cr.bottom, C_LINE);
        for (int i = 1; i < r->n; i++) {
            if ((GetWindowLongW(h, GWL_STYLE) & RBS_BANDBORDERS) && !IsRectEmpty(&r->b[i].r)) {
                cc_fill(dc, r->b[i].r.left, r->b[i].r.top + 3, r->b[i].r.left + 1, r->b[i].r.bottom - 3, C_LINE);
            }
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_COMMAND: case WM_NOTIFY:
        /* Lo que dicen las barras de adentro va a la ventana de la rebar. */
        return SendMessageW(GetParent(h), msg, wp, lp);
    case CCM_SETUNICODEFORMAT: case CCM_GETUNICODEFORMAT: return TRUE;
    case CCM_SETVERSION: case CCM_GETVERSION: return 6;
    case RB_SETBARINFO: return TRUE;
    case RB_GETBARINFO: return TRUE;
    case RB_INSERTBANDW: case RB_INSERTBANDA: {
        const REBARBANDINFOW *bi = (const REBARBANDINFOW *)lp;
        if (bi == NULL || r->n >= MAX_BANDS) return FALSE;
        int at = (int)wp;
        if (at < 0 || at > r->n) at = r->n;
        MoveMemory(&r->b[at + 1], &r->b[at], (size_t)(r->n - at) * sizeof(struct band));
        ZeroMemory(&r->b[at], sizeof(struct band));
        r->b[at].cx = 100;
        r->n++;
        rb_set(r, at, bi, msg == RB_INSERTBANDA);
        rb_fit(r);
        return TRUE;
    }
    case RB_SETBANDINFOW: case RB_SETBANDINFOA: {
        BOOL ok = rb_set(r, (int)wp, (const REBARBANDINFOW *)lp, msg == RB_SETBANDINFOA);
        rb_fit(r);
        return ok;
    }
    case RB_GETBANDINFOW: {
        REBARBANDINFOW *bi = (REBARBANDINFOW *)lp;
        int i = (int)wp;
        if (bi == NULL || i < 0 || i >= r->n) return FALSE;
        struct band *b = &r->b[i];
        if (bi->fMask & RBBIM_STYLE) bi->fStyle = b->style;
        if (bi->fMask & RBBIM_CHILD) bi->hwndChild = b->child;
        if (bi->fMask & RBBIM_CHILDSIZE) { bi->cxMinChild = (UINT)b->min_cx; bi->cyMinChild = (UINT)b->min_cy; }
        if (bi->fMask & RBBIM_SIZE) bi->cx = (UINT)(b->r.right - b->r.left);
        if (bi->fMask & RBBIM_LPARAM) bi->lParam = b->lp;
        if (bi->fMask & RBBIM_ID) bi->wID = b->id;
        return TRUE;
    }
    case RB_DELETEBAND: {
        int i = (int)wp;
        if (i < 0 || i >= r->n) return FALSE;
        if (r->b[i].child) ShowWindow(r->b[i].child, SW_HIDE);
        cc_free(r->b[i].text);
        MoveMemory(&r->b[i], &r->b[i + 1], (size_t)(r->n - i - 1) * sizeof(struct band));
        r->n--;
        rb_fit(r);
        return TRUE;
    }
    case RB_GETBANDCOUNT: return r->n;
    case RB_GETROWCOUNT: return r->n > 0 ? 1 : 0;
    case RB_GETROWHEIGHT: case RB_GETBARHEIGHT: return rb_height(r);
    case RB_SHOWBAND: {
        int i = (int)wp;
        if (i < 0 || i >= r->n) return FALSE;
        if (lp) r->b[i].style &= ~RBBS_HIDDEN; else r->b[i].style |= RBBS_HIDDEN;
        if (lp && r->b[i].child) ShowWindow(r->b[i].child, SW_SHOW);
        rb_fit(r);
        return TRUE;
    }
    case RB_GETRECT: {
        RECT *rc = (RECT *)lp;
        if (rc == NULL || (int)wp < 0 || (int)wp >= r->n) return FALSE;
        *rc = r->b[wp].r;
        return TRUE;
    }
    case RB_MAXIMIZEBAND: case RB_MINIMIZEBAND: rb_layout(r); return 0;
    case RB_SIZETORECT: rb_fit(r); return TRUE;
    case RB_IDTOINDEX: for (int i = 0; i < r->n; i++) if (r->b[i].id == (UINT)wp) return i; return -1;
    case RB_SETBKCOLOR: case RB_SETTEXTCOLOR: return CLR_DEFAULT;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* ============================ ComboBoxEx ============================ */

#define MAX_CB_ITEMS 512
#define ARROW_W 18

struct cbitem {
    WCHAR *text;
    int image, selimage, indent;
    LPARAM lp;
};

struct combo {
    HWND h, edit;
    WNDPROC edit_proc;
    struct cbitem items[MAX_CB_ITEMS];
    int n, sel;
    HIMAGELIST il;
    DWORD exstyle;
    HFONT font;
    BOOL editing;
};

static struct combo *CB(HWND h) { return (struct combo *)GetWindowLongPtrW(h, 0); }
static BOOL cb_has_edit(struct combo *c) { return (GetWindowLongW(c->h, GWL_STYLE) & 3) != CBS_DROPDOWNLIST; }

static void cb_command(struct combo *c, UINT code) {
    SendMessageW(GetParent(c->h), WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(c->h), code), (LPARAM)c->h);
}

static void cb_layout(struct combo *c) {
    if (c->edit == NULL) return;
    RECT r;
    GetClientRect(c->h, &r);
    int icon = c->il != NULL ? 20 : 0;
    MoveWindow(c->edit, 3 + icon, 2, r.right - ARROW_W - 5 - icon, r.bottom - 4, TRUE);
}

static void cb_show_sel(struct combo *c) {
    if (c->edit != NULL && c->sel >= 0 && c->sel < c->n) SetWindowTextW(c->edit, c->items[c->sel].text);
    InvalidateRect(c->h, NULL, TRUE);
}

static void cb_dropdown(struct combo *c) {
    cb_command(c, CBN_DROPDOWN);
    if (c->n == 0) { cb_command(c, CBN_CLOSEUP); return; }
    HMENU m = CreatePopupMenu();
    if (m == NULL) return;
    for (int i = 0; i < c->n && i < 60; i++) {
        WCHAR buf[300];
        int k = 0;
        for (int j = 0; j < c->items[i].indent && k < 40; j++) { buf[k++] = ' '; buf[k++] = ' '; buf[k++] = ' '; }
        lstrcpynW(buf + k, c->items[i].text ? c->items[i].text : L"", 300 - k);
        AppendMenuW(m, MF_STRING | (i == c->sel ? MF_CHECKED : 0), (UINT_PTR)(i + 1), buf);
    }
    RECT wr;
    GetWindowRect(c->h, &wr);
    HWND h = c->h;
    int pick = (int)TrackPopupMenuEx(m, TPM_RETURNCMD, wr.left, wr.bottom, h, NULL);
    DestroyMenu(m);
    if (!IsWindow(h)) return;
    if (pick > 0) {
        c->sel = pick - 1;
        cb_show_sel(c);
        cb_command(c, CBN_SELCHANGE);
        cb_command(c, CBN_SELENDOK);
    } else {
        cb_command(c, CBN_SELENDCANCEL);
    }
    if (IsWindow(h)) cb_command(c, CBN_CLOSEUP);
}

/* El texto editable: Intro y Esc terminan la edición (CBEN_ENDEDIT). */
static LRESULT CALLBACK cb_edit_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    HWND owner = GetParent(h);
    struct combo *c = owner != NULL ? CB(owner) : NULL;
    if (c == NULL || c->edit_proc == NULL) return DefWindowProcW(h, msg, wp, lp);
    WNDPROC orig = c->edit_proc;
    switch (msg) {
    case WM_SETFOCUS:
        if (!c->editing) {
            c->editing = TRUE;
            NMHDR nm;
            cc_notify(c->h, CBEN_BEGINEDIT, &nm);
        }
        InvalidateRect(c->h, NULL, TRUE);
        break;
    case WM_KILLFOCUS:
        c->editing = FALSE;
        InvalidateRect(c->h, NULL, TRUE);
        break;
    case WM_KEYDOWN:
        if (wp == VK_RETURN || wp == VK_ESCAPE) {
            NMCBEENDEDITW nm;
            ZeroMemory(&nm, sizeof(nm));
            nm.fChanged = TRUE;
            nm.iNewSelection = c->sel;
            nm.iWhy = wp == VK_RETURN ? CBENF_RETURN : CBENF_ESCAPE;
            GetWindowTextW(h, nm.szText, CBEMAXSTRLEN);
            c->editing = FALSE;
            cc_notify(c->h, CBEN_ENDEDITW, &nm.hdr);
            return 0;
        }
        if (wp == VK_DOWN && (GetKeyState(VK_MENU) & 0x8000)) { cb_dropdown(c); return 0; }
        break;
    case WM_CHAR:
        if (wp == '\r' || wp == 27) return 0;
        break;
    }
    return CallWindowProcW(orig, h, msg, wp, lp);
}

static int cb_insert(struct combo *c, const COMBOBOXEXITEMW *it, BOOL ansi) {
    if (it == NULL || c->n >= MAX_CB_ITEMS) return -1;
    int at = (int)it->iItem;
    if (at < 0 || at > c->n) at = c->n;
    MoveMemory(&c->items[at + 1], &c->items[at], (size_t)(c->n - at) * sizeof(struct cbitem));
    struct cbitem *e = &c->items[at];
    ZeroMemory(e, sizeof(*e));
    if ((it->mask & CBEIF_TEXT) && it->pszText != LPSTR_TEXTCALLBACKW) e->text = ansi ? cc_dup_a((LPCSTR)it->pszText) : cc_dup(it->pszText);
    if (e->text == NULL) e->text = cc_dup(L"");
    e->image = (it->mask & CBEIF_IMAGE) ? it->iImage : -1;
    e->selimage = (it->mask & CBEIF_SELECTEDIMAGE) ? it->iSelectedImage : e->image;
    e->indent = (it->mask & CBEIF_INDENT) ? it->iIndent : 0;
    e->lp = (it->mask & CBEIF_LPARAM) ? it->lParam : 0;
    c->n++;
    if (c->sel >= at) c->sel++;
    return at;
}

static BOOL cb_set(struct combo *c, const COMBOBOXEXITEMW *it) {
    if (it == NULL) return FALSE;
    int i = (int)it->iItem;
    if (i == -1) {
        /* La parte de arriba (lo que se ve): texto e ícono. */
        if ((it->mask & CBEIF_TEXT) && c->edit != NULL && it->pszText != NULL && it->pszText != LPSTR_TEXTCALLBACKW) {
            SetWindowTextW(c->edit, it->pszText);
        }
        if (it->mask & CBEIF_IMAGE) {
            /* Se guarda en un elemento invisible al final del arreglo. */
            c->items[MAX_CB_ITEMS - 1].image = it->iImage;
        }
        InvalidateRect(c->h, NULL, TRUE);
        return TRUE;
    }
    if (i < 0 || i >= c->n) return FALSE;
    struct cbitem *e = &c->items[i];
    if ((it->mask & CBEIF_TEXT) && it->pszText != LPSTR_TEXTCALLBACKW) { cc_free(e->text); e->text = cc_dup(it->pszText); }
    if (it->mask & CBEIF_IMAGE) e->image = it->iImage;
    if (it->mask & CBEIF_SELECTEDIMAGE) e->selimage = it->iSelectedImage;
    if (it->mask & CBEIF_INDENT) e->indent = it->iIndent;
    if (it->mask & CBEIF_LPARAM) e->lp = it->lParam;
    InvalidateRect(c->h, NULL, TRUE);
    return TRUE;
}

static void cb_paint(struct combo *c) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(c->h, &ps);
    RECT r;
    GetClientRect(c->h, &r);
    BOOL focused = GetFocus() == c->h || GetFocus() == c->edit;
    cc_fill(dc, r.left, r.top, r.right, r.bottom, RGB(0xff, 0xff, 0xff));
    COLORREF bc = focused ? RGB(0x8d, 0xa9, 0xdc) : RGB(0xc4, 0xca, 0xd3);
    cc_fill(dc, r.left, r.top, r.right, r.top + 1, bc);
    cc_fill(dc, r.left, r.bottom - 1, r.right, r.bottom, bc);
    cc_fill(dc, r.left, r.top, r.left + 1, r.bottom, bc);
    cc_fill(dc, r.right - 1, r.top, r.right, r.bottom, bc);
    /* Flecha de la lista. */
    int ax = r.right - ARROW_W + 4, ay = r.bottom / 2 - 2;
    cc_fill(dc, r.right - ARROW_W, r.top + 3, r.right - ARROW_W + 1, r.bottom - 3, RGB(0xe1, 0xe4, 0xe9));
    for (int k = 0; k < 4; k++) cc_fill(dc, ax + k, ay + k, ax + 8 - k, ay + k + 1, RGB(0x4a, 0x52, 0x5e));
    int img = c->sel >= 0 && c->sel < c->n ? c->items[c->sel].image : c->items[MAX_CB_ITEMS - 1].image;
    if (c->il != NULL && img >= 0) {
        int cx = 16, cy = 16;
        ImageList_GetIconSize(c->il, &cx, &cy);
        ImageList_Draw(c->il, img, dc, 4, (r.bottom - cy) / 2, ILD_TRANSPARENT);
    }
    if (c->edit == NULL && c->sel >= 0 && c->sel < c->n) {
        if (c->font) SelectObject(dc, c->font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, C_TEXT);
        RECT tr = { 4 + (c->il ? 20 : 0), 0, r.right - ARROW_W - 2, r.bottom };
        DrawTextW(dc, c->items[c->sel].text, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    EndPaint(c->h, &ps);
}

static LRESULT CALLBACK comboex_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    struct combo *c = CB(h);
    if (c == NULL) {
        if (msg == WM_NCCREATE) {
            c = cc_alloc(sizeof(*c));
            if (c == NULL) return FALSE;
            c->h = h;
            c->sel = -1;
            c->items[MAX_CB_ITEMS - 1].image = -1;
            c->font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
            SetWindowLongPtrW(h, 0, (LONG_PTR)c);
            return TRUE;
        }
        return DefWindowProcW(h, msg, wp, lp);
    }
    switch (msg) {
    case WM_CREATE: {
        /* Se ve una línea; la lista se despliega aparte. */
        RECT wr;
        GetWindowRect(h, &wr);
        int hh = MoneFontHeight(c->font) + 10;
        if (hh < 24) hh = 24;
        HWND parent = GetParent(h);
        POINT p = { wr.left, wr.top };
        if (parent) ScreenToClient(parent, &p);
        SetWindowPos(h, NULL, p.x, p.y, wr.right - wr.left, hh, SWP_NOZORDER);
        if (cb_has_edit(c)) {
            c->edit = CreateWindowExW(0, L"Edit", NULL, WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10, 10, h,
                                      (HMENU)(UINT_PTR)1001, comctl_self, NULL);
            if (c->edit != NULL) {
                c->edit_proc = (WNDPROC)SetWindowLongPtrW(c->edit, GWLP_WNDPROC, (LONG_PTR)cb_edit_proc);
                SendMessageW(c->edit, WM_SETFONT, (WPARAM)c->font, 0);
            }
        }
        cb_layout(c);
        return 0;
    }
    case WM_NCDESTROY:
        for (int i = 0; i < c->n; i++) cc_free(c->items[i].text);
        SetWindowLongPtrW(h, 0, 0);
        cc_free(c);
        return 0;
    case WM_SIZE: cb_layout(c); InvalidateRect(h, NULL, TRUE); return 0;
    case WM_PAINT: cb_paint(c); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SETFONT:
        c->font = wp ? (HFONT)wp : (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        if (c->edit) SendMessageW(c->edit, WM_SETFONT, wp, lp);
        return 0;
    case WM_GETFONT: return (LRESULT)c->font;
    case WM_SETFOCUS: if (c->edit) SetFocus(c->edit); return 0;
    case WM_LBUTTONDOWN: {
        RECT r;
        GetClientRect(h, &r);
        int x = (short)LOWORD(lp);
        if (c->edit == NULL || x >= r.right - ARROW_W) cb_dropdown(c);
        else SetFocus(c->edit);
        return 0;
    }
    case WM_COMMAND:
        /* La casilla de texto avisa de cambios: se pasan como de la casilla entera. */
        if ((HWND)lp == c->edit && c->edit != NULL) {
            UINT code = HIWORD(wp);
            if (code == EN_CHANGE) cb_command(c, CBN_EDITCHANGE);
            else if (code == EN_UPDATE) cb_command(c, CBN_EDITUPDATE);
            else if (code == EN_SETFOCUS) cb_command(c, CBN_SETFOCUS);
            else if (code == EN_KILLFOCUS) cb_command(c, CBN_KILLFOCUS);
        }
        return 0;
    case WM_SETTEXT:
        if (c->edit) return SetWindowTextW(c->edit, (LPCWSTR)lp);
        return TRUE;
    case WM_GETTEXT:
        if (c->edit) return GetWindowTextW(c->edit, (LPWSTR)lp, (int)wp);
        if (wp == 0 || lp == 0) return 0;
        lstrcpynW((LPWSTR)lp, c->sel >= 0 && c->sel < c->n ? c->items[c->sel].text : L"", (int)wp);
        return lstrlenW((LPWSTR)lp);
    case WM_GETTEXTLENGTH:
        if (c->edit) return GetWindowTextLengthW(c->edit);
        return c->sel >= 0 && c->sel < c->n ? lstrlenW(c->items[c->sel].text) : 0;

    case CCM_SETUNICODEFORMAT: return TRUE;
    case CCM_GETUNICODEFORMAT: return TRUE;
    case CBEM_SETIMAGELIST: { HIMAGELIST o = c->il; c->il = (HIMAGELIST)lp; cb_layout(c); InvalidateRect(h, NULL, TRUE); return (LRESULT)o; }
    case CBEM_GETIMAGELIST: return (LRESULT)c->il;
    case CBEM_SETEXTENDEDSTYLE: { DWORD o = c->exstyle, m = wp ? (DWORD)wp : 0xffffffffu; c->exstyle = (o & ~m) | ((DWORD)lp & m); return o; }
    case CBEM_GETEXTENDEDSTYLE: return c->exstyle;
    case CBEM_GETEDITCONTROL: return (LRESULT)c->edit;
    case CBEM_GETCOMBOCONTROL: return (LRESULT)h;
    case CBEM_HASEDITCHANGED: return FALSE;
    case CBEM_INSERTITEMW: return cb_insert(c, (const COMBOBOXEXITEMW *)lp, FALSE);
    case CBEM_INSERTITEMA: return cb_insert(c, (const COMBOBOXEXITEMW *)lp, TRUE);
    case CBEM_SETITEMW: return cb_set(c, (const COMBOBOXEXITEMW *)lp);
    case CBEM_GETITEMW: {
        COMBOBOXEXITEMW *it = (COMBOBOXEXITEMW *)lp;
        if (it == NULL) return FALSE;
        int i = (int)it->iItem;
        if (i == -1) i = c->sel;
        if (i < 0 || i >= c->n) return FALSE;
        struct cbitem *e = &c->items[i];
        if ((it->mask & CBEIF_TEXT) && it->pszText && it->cchTextMax > 0) lstrcpynW(it->pszText, e->text, it->cchTextMax);
        if (it->mask & CBEIF_IMAGE) it->iImage = e->image;
        if (it->mask & CBEIF_SELECTEDIMAGE) it->iSelectedImage = e->selimage;
        if (it->mask & CBEIF_INDENT) it->iIndent = e->indent;
        if (it->mask & CBEIF_LPARAM) it->lParam = e->lp;
        return TRUE;
    }
    case CB_DELETESTRING: {
        int i = (int)wp;
        if (i < 0 || i >= c->n) return CB_ERR;
        cc_free(c->items[i].text);
        MoveMemory(&c->items[i], &c->items[i + 1], (size_t)(c->n - i - 1) * sizeof(struct cbitem));
        c->n--;
        if (c->sel == i) c->sel = -1; else if (c->sel > i) c->sel--;
        return c->n;
    }
    case CB_ADDSTRING: case CB_INSERTSTRING: {
        COMBOBOXEXITEMW it;
        ZeroMemory(&it, sizeof(it));
        it.mask = CBEIF_TEXT;
        it.iItem = msg == CB_ADDSTRING ? -1 : (INT_PTR)(int)wp;
        it.pszText = (LPWSTR)lp;
        return cb_insert(c, &it, FALSE);
    }
    case CB_RESETCONTENT:
        for (int i = 0; i < c->n; i++) cc_free(c->items[i].text);
        c->n = 0;
        c->sel = -1;
        InvalidateRect(h, NULL, TRUE);
        return CB_OKAY;
    case CB_GETCOUNT: return c->n;
    case CB_GETCURSEL: return c->sel;
    case CB_SETCURSEL:
        if ((int)wp < -1 || (int)wp >= c->n) { c->sel = -1; return CB_ERR; }
        c->sel = (int)wp;
        if (c->sel >= 0) cb_show_sel(c); else InvalidateRect(h, NULL, TRUE);
        return c->sel;
    case CB_GETITEMDATA: return (int)wp >= 0 && (int)wp < c->n ? c->items[wp].lp : CB_ERR;
    case CB_SETITEMDATA: if ((int)wp < 0 || (int)wp >= c->n) return CB_ERR; c->items[wp].lp = lp; return TRUE;
    case CB_GETLBTEXTLEN: return (int)wp >= 0 && (int)wp < c->n ? lstrlenW(c->items[wp].text) : CB_ERR;
    case CB_GETLBTEXT:
        if ((int)wp < 0 || (int)wp >= c->n || lp == 0) return CB_ERR;
        lstrcpyW((LPWSTR)lp, c->items[wp].text);
        return lstrlenW(c->items[wp].text);
    case CB_SHOWDROPDOWN: if (wp) cb_dropdown(c); return TRUE;
    case CB_GETDROPPEDSTATE: return FALSE;
    case CB_SETEDITSEL: return c->edit ? SendMessageW(c->edit, EM_SETSEL, (WPARAM)(short)LOWORD(lp), (LPARAM)(short)HIWORD(lp)) : CB_ERR;
    case CB_LIMITTEXT: return c->edit ? SendMessageW(c->edit, EM_LIMITTEXT, wp, 0) : TRUE;
    case CB_SETITEMHEIGHT: case CB_SETEXTENDEDUI: case CB_SETDROPPEDWIDTH: return 0;
    case CB_GETITEMHEIGHT: return MoneFontHeight(c->font) + 4;
    case CB_FINDSTRINGEXACT: {
        for (int i = (int)wp + 1; i < c->n; i++) if (lp && lstrcmpiW(c->items[i].text, (LPCWSTR)lp) == 0) return i;
        return CB_ERR;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* La clase de las sugerencias (tooltips): por ahora no muestra nada, pero
 * existe para los programas que la crean. */
static LRESULT CALLBACK tooltip_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(h, &ps); EndPaint(h, &ps); return 0; }
    case TTM_ADDTOOLW: case TTM_ADDTOOLA: return TRUE;
    case TTM_GETTOOLCOUNT: return 0;
    }
    if (msg >= WM_USER) return 0;
    return DefWindowProcW(h, msg, wp, lp);
}

void bars_register(void) {
    WNDCLASSEXW wc = { sizeof(wc), CS_GLOBALCLASS | CS_DBLCLKS, toolbar_proc, 0, sizeof(void *), comctl_self, NULL,
                       NULL, NULL, NULL, TOOLBARCLASSNAMEW, NULL };
    RegisterClassExW(&wc);
    wc.lpfnWndProc = rebar_proc;
    wc.style = CS_GLOBALCLASS;
    wc.lpszClassName = REBARCLASSNAMEW;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = comboex_proc;
    wc.lpszClassName = WC_COMBOBOXEXW;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = tooltip_proc;
    wc.lpszClassName = TOOLTIPS_CLASSW;
    RegisterClassExW(&wc);
}
