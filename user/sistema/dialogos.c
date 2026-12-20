/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Cuadros de diálogo de la user32.dll de MONE (desde los recursos del
 * programa o desde memoria) y los controles Lista (ListBox) y Lista
 * desplegable (ComboBox). */
#define WINUSERAPI
#include <windows.h>
#include "gdi_mone.h"
#include "user32_int.h"

#define MAX_LIST_ITEMS 4096
#define LIST_ITEM_H    18
#define TEMPLATE_MAX   65536   /* Plantillas en memoria sin tamaño conocido. */

/* ---- Lectura segura de la plantilla ---- */

struct reader {
    const BYTE *p, *end;
    BOOL bad;
};

static WORD rd16(struct reader *r) {
    if (r->p + 2 > r->end) { r->bad = TRUE; return 0; }
    WORD v = (WORD)(r->p[0] | (r->p[1] << 8));
    r->p += 2;
    return v;
}

static DWORD rd32(struct reader *r) {
    DWORD lo = rd16(r);
    return lo | ((DWORD)rd16(r) << 16);
}

static void align4(struct reader *r, const BYTE *base) {
    size_t off = (size_t)(r->p - base);
    r->p += (4 - off % 4) % 4;
    if (r->p > r->end) r->bad = TRUE;
}

/* Cadena o número (0xffff + número). *ord recibe el número, o 0. */
static const WCHAR *rd_sz_or_ord(struct reader *r, WORD *ord) {
    *ord = 0;
    if (r->p + 2 > r->end) { r->bad = TRUE; return L""; }
    WORD first = (WORD)(r->p[0] | (r->p[1] << 8));
    if (first == 0x0000) { r->p += 2; return L""; }
    if (first == 0xffff) { r->p += 2; *ord = rd16(r); return NULL; }
    const WCHAR *s = (const WCHAR *)r->p;
    while (rd16(r) != 0 && !r->bad) {}
    return r->bad ? L"" : s;
}

/* ---- Datos del diálogo ---- */

struct dlg {
    BOOL ended;
    INT_PTR result;
    int def_id;
};

#define DLG_PROC(w) ((DLGPROC)GetWindowLongPtrW((w)->handle, DWLP_DLGPROC))

static LRESULT CALLBACK dialog_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp);
static LRESULT CALLBACK listbox_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp);
static LRESULT CALLBACK combo_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp);
#define COMBO_EDIT_ID 1001

void dialogs_init(void) {
    WNDCLASSEXW wc = { sizeof(wc), 0, dialog_proc, 0, DLGWINDOWEXTRA, NULL, NULL, NULL, (HBRUSH)(COLOR_BTNFACE + 1),
                       NULL, L"#32770", NULL };
    RegisterClassExW(&wc);
    register_builtin(L"ListBox", listbox_proc, CTRL_LISTBOX);
    register_builtin(L"ComboBox", combo_proc, CTRL_COMBOBOX);
}

static LRESULT CALLBACK dialog_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    struct wnd *w = W(h);
    if (w == NULL) return 0;
    DLGPROC proc = DLG_PROC(w);
    if (proc != NULL) {
        SetWindowLongPtrW(h, DWLP_MSGRESULT, 0);
        INT_PTR r = proc(h, msg, wp, lp);
        if (W(h) == NULL) return 0;
        if (r) {
            switch (msg) { /* Estos devuelven el valor directo, no en DWLP_MSGRESULT. */
            case WM_CTLCOLORMSGBOX: case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: case WM_CTLCOLORBTN:
            case WM_CTLCOLORDLG: case WM_CTLCOLORSCROLLBAR: case WM_CTLCOLORSTATIC: case WM_COMPAREITEM:
            case WM_VKEYTOITEM: case WM_CHARTOITEM: case WM_QUERYDRAGICON: case WM_INITDIALOG:
                return r;
            }
            return GetWindowLongPtrW(h, DWLP_MSGRESULT);
        }
    }
    return DefDlgProcW(h, msg, wp, lp);
}

LRESULT WINAPI DefDlgProcW(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    struct wnd *w = W(h);
    if (w == NULL) return 0;
    struct dlg *d = w->data;
    switch (msg) {
    case WM_CLOSE:
        post(h, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), (LPARAM)GetDlgItem(h, IDCANCEL));
        return 0;
    case WM_INITDIALOG:
        return 0;
    case DM_GETDEFID:
        return d != NULL && d->def_id ? MAKELONG(d->def_id, DC_HASDEFID) : 0;
    case DM_SETDEFID:
        if (d != NULL) d->def_id = (int)wp;
        return TRUE;
    case WM_NCDESTROY:
        release(d);
        w->data = NULL;
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT WINAPI DefDlgProcA(HWND h, UINT msg, WPARAM wp, LPARAM lp) { return DefDlgProcW(h, msg, wp, lp); }

BOOL WINAPI EndDialog(HWND h, INT_PTR result) {
    struct wnd *w = W(h);
    struct dlg *d = w ? w->data : NULL;
    if (d == NULL) return FALSE;
    d->ended = TRUE;
    d->result = result;
    ShowWindow(h, SW_HIDE);
    return TRUE;
}

/* Unidades de diálogo a puntos, con la letra de 8x16: x * 8 / 4 e y * 16 / 8. */
static int dlu_x(int v) { return v * 2; }
static int dlu_y(int v) { return v * 2; }

LONG WINAPI GetDialogBaseUnits(void) { return MAKELONG(8, 16); }

BOOL WINAPI MapDialogRect(HWND h, LPRECT r) {
    (void)h;
    if (r == NULL) return FALSE;
    r->left = dlu_x(r->left); r->right = dlu_x(r->right);
    r->top = dlu_y(r->top); r->bottom = dlu_y(r->bottom);
    return TRUE;
}

static LPCWSTR class_by_number(WORD n) {
    switch (n) {
    case 0x80: return L"Button";
    case 0x81: return L"Edit";
    case 0x82: return L"Static";
    case 0x83: return L"ListBox";
    case 0x84: return L"Static";   /* Barra de desplazamiento: todavía no. */
    case 0x85: return L"ComboBox";
    default: return L"Static";
    }
}

/* Crea el diálogo desde la plantilla (DLGTEMPLATE o DLGTEMPLATEEX). */
static HWND create_dialog(HINSTANCE inst, const void *tpl, size_t size, HWND owner, DLGPROC proc, LPARAM param) {
    struct reader r = { tpl, (const BYTE *)tpl + size, FALSE };
    const BYTE *base = tpl;
    if (tpl == NULL || size < 18) return NULL;
    BOOL ex = ((const WORD *)tpl)[0] == 1 && ((const WORD *)tpl)[1] == 0xffff;
    DWORD style, exstyle;
    WORD count;
    if (ex) {
        r.p += 4;
        rd32(&r); /* helpID */
        exstyle = rd32(&r);
        style = rd32(&r);
    } else {
        style = rd32(&r);
        exstyle = rd32(&r);
    }
    count = rd16(&r);
    short x = (short)rd16(&r), y = (short)rd16(&r), cx = (short)rd16(&r), cy = (short)rd16(&r);
    WORD ord;
    const WCHAR *menu_name = rd_sz_or_ord(&r, &ord);
    WORD menu_ord = ord;
    rd_sz_or_ord(&r, &ord); /* Clase propia: se usa la de diálogo. */
    const WCHAR *title = rd_sz_or_ord(&r, &ord);
    if (style & DS_SETFONT) {
        rd16(&r);
        if (ex) { rd16(&r); rd16(&r); }
        rd_sz_or_ord(&r, &ord);
    }
    if (r.bad || count > 255) return NULL;

    HMENU menu = NULL;
    if (menu_ord != 0) menu = LoadMenuW(inst, MAKEINTRESOURCEW(menu_ord));
    else if (menu_name != NULL && menu_name[0] != 0) menu = LoadMenuW(inst, menu_name);
    RECT cr = { 0, 0, dlu_x(cx), dlu_y(cy) };
    /* Un diálogo hijo (DS_CONTROL | WS_CHILD) va adentro de owner, en su lugar
     * de la plantilla; los demás son ventanas propias. */
    BOOL child = (style & WS_CHILD) && owner != NULL;
    DWORD wstyle = (style & ~(WS_VISIBLE | WS_CHILD)) | WS_CLIPCHILDREN;
    int px = CW_USEDEFAULT, py = CW_USEDEFAULT;
    if (child) {
        wstyle = (style & ~(WS_VISIBLE | WS_POPUP | WS_CAPTION | WS_BORDER)) | WS_CHILD;
        px = dlu_x(x);
        py = dlu_y(y);
        menu = NULL;
    } else {
        if (!(wstyle & WS_POPUP) && !(wstyle & WS_CAPTION)) wstyle |= WS_CAPTION;
        AdjustWindowRectEx(&cr, wstyle, menu != NULL, exstyle);
    }
    struct dlg *d = alloc(sizeof(*d));
    if (d == NULL) return NULL;
    HWND h = CreateWindowExW(exstyle, L"#32770", title != NULL ? title : L"", wstyle, px, py,
                             cr.right - cr.left, cr.bottom - cr.top, owner, menu, inst, NULL);
    struct wnd *w = W(h);
    if (w == NULL) { release(d); return NULL; }
    w->data = d;
    SetWindowLongPtrW(h, DWLP_DLGPROC, (LONG_PTR)proc);
    HWND first = NULL;
    for (int i = 0; i < count && !r.bad; i++) {
        align4(&r, base);
        DWORD istyle, iexstyle, id;
        if (ex) {
            rd32(&r); /* helpID */
            iexstyle = rd32(&r);
            istyle = rd32(&r);
        } else {
            istyle = rd32(&r);
            iexstyle = rd32(&r);
        }
        short ix = (short)rd16(&r), iy = (short)rd16(&r), icx = (short)rd16(&r), icy = (short)rd16(&r);
        id = ex ? rd32(&r) : rd16(&r);
        WORD cls_ord, text_ord;
        const WCHAR *cls = rd_sz_or_ord(&r, &cls_ord);
        const WCHAR *text = rd_sz_or_ord(&r, &text_ord);
        WORD extra = rd16(&r);
        if (r.p + extra > r.end) r.bad = TRUE;
        else r.p += extra;
        if (r.bad) break;
        LPCWSTR class_name = cls_ord ? class_by_number(cls_ord) : cls;
        HWND c = CreateWindowExW(iexstyle, class_name, text != NULL ? text : L"", istyle | WS_CHILD, dlu_x(ix), dlu_y(iy),
                                 dlu_x(icx), dlu_y(icy), h, (HMENU)(ULONG_PTR)id, inst, NULL);
        if (c == NULL) /* Una clase que MONE no tiene: un texto en su lugar, para que el diálogo abra igual. */
            c = CreateWindowExW(0, L"Static", text != NULL ? text : L"", WS_CHILD | (istyle & WS_VISIBLE), dlu_x(ix),
                                dlu_y(iy), dlu_x(icx), dlu_y(icy), h, (HMENU)(ULONG_PTR)id, inst, NULL);
        if (first == NULL && c != NULL && (istyle & WS_TABSTOP) && !(istyle & WS_DISABLED)) first = c;
        if (c != NULL && (istyle & BS_TYPEMASK) == BS_DEFPUSHBUTTON && class_name != NULL && cls_ord == 0x80) d->def_id = (int)id;
    }
    if (r.bad) {
        DestroyWindow(h);
        return NULL;
    }
    if (d->def_id == 0 && GetDlgItem(h, IDOK) != NULL) d->def_id = IDOK;
    if (SendMessageW(h, WM_INITDIALOG, (WPARAM)first, param) && first != NULL) SetFocus(first);
    if (W(h) != NULL && (style & WS_VISIBLE)) ShowWindow(h, SW_SHOW);
    return W(h) != NULL ? h : NULL;
}

static const void *find_template(HINSTANCE inst, LPCWSTR name, size_t *size) {
    if (inst == NULL) inst = GetModuleHandleW(NULL);
    HRSRC res = FindResourceW(inst, name, (LPCWSTR)RT_DIALOG);
    if (res == NULL) return NULL;
    *size = SizeofResource(inst, res);
    return LockResource(LoadResource(inst, res));
}

HWND WINAPI CreateDialogIndirectParamW(HINSTANCE inst, LPCDLGTEMPLATEW tpl, HWND owner, DLGPROC proc, LPARAM param) {
    return create_dialog(inst, tpl, TEMPLATE_MAX, owner, proc, param);
}

HWND WINAPI CreateDialogParamW(HINSTANCE inst, LPCWSTR name, HWND owner, DLGPROC proc, LPARAM param) {
    size_t size = 0;
    const void *tpl = find_template(inst, name, &size);
    if (tpl == NULL) { SetLastError(ERROR_RESOURCE_NAME_NOT_FOUND); return NULL; }
    return create_dialog(inst, tpl, size, owner, proc, param);
}

HWND WINAPI CreateDialogParamA(HINSTANCE inst, LPCSTR name, HWND owner, DLGPROC proc, LPARAM param) {
    if (IS_INTRESOURCE(name)) return CreateDialogParamW(inst, (LPCWSTR)name, owner, proc, param);
    WCHAR *n = a_to_w(name);
    HWND h = CreateDialogParamW(inst, n, owner, proc, param);
    release(n);
    return h;
}

/* Muestra el diálogo y espera a EndDialog. */
static INT_PTR run_modal(HWND h, HWND owner) {
    if (h == NULL) return -1;
    struct wnd *w = W(h);
    struct dlg *d = w->data;
    if (owner != NULL) EnableWindow(owner, FALSE);
    ShowWindow(h, SW_SHOW);
    MSG m;
    INT_PTR result = IDCANCEL;
    while (W(h) != NULL && !d->ended) {
        if (!GetMessageW(&m, NULL, 0, 0)) { PostQuitMessage((int)m.wParam); break; }
        /* Mientras está abierto, el resto del programa no recibe mouse ni teclado. */
        struct wnd *t = W(m.hwnd);
        if (t != NULL && top_of(t) != w && m.message >= WM_KEYFIRST && m.message <= WM_MOUSELAST) {
            struct wnd *tt = top_of(t);
            if (tt == NULL || !tt->popup) continue;
        }
        if (!IsDialogMessageW(h, &m)) DispatchMessageW(&m);
    }
    if (W(h) != NULL) {
        result = d->result;
        DestroyWindow(h);
    }
    if (owner != NULL && IsWindow(owner)) { EnableWindow(owner, TRUE); SetForegroundWindow(owner); }
    return result;
}

INT_PTR WINAPI DialogBoxIndirectParamW(HINSTANCE inst, LPCDLGTEMPLATEW tpl, HWND owner, DLGPROC proc, LPARAM param) {
    return run_modal(create_dialog(inst, tpl, TEMPLATE_MAX, owner, proc, param), owner);
}

INT_PTR WINAPI DialogBoxParamW(HINSTANCE inst, LPCWSTR name, HWND owner, DLGPROC proc, LPARAM param) {
    return run_modal(CreateDialogParamW(inst, name, owner, proc, param), owner);
}

INT_PTR WINAPI DialogBoxParamA(HINSTANCE inst, LPCSTR name, HWND owner, DLGPROC proc, LPARAM param) {
    return run_modal(CreateDialogParamA(inst, name, owner, proc, param), owner);
}

INT_PTR WINAPI DialogBoxIndirectParamA(HINSTANCE inst, LPCDLGTEMPLATEA tpl, HWND owner, DLGPROC proc, LPARAM param) {
    return DialogBoxIndirectParamW(inst, (LPCDLGTEMPLATEW)tpl, owner, proc, param);
}

/* ---- Teclado en los diálogos: Tab, Intro y Esc ---- */

static BOOL in_tree(struct wnd *root, struct wnd *w) {
    for (; w != NULL; w = w->parent) if (w == root) return TRUE;
    return FALSE;
}

HWND WINAPI GetNextDlgTabItem(HWND dlg, HWND from, BOOL previous) {
    struct wnd *d = W(dlg);
    if (d == NULL) return NULL;
    struct wnd *list[256];
    int n = 0, at = -1;
    for (struct wnd *c = d->child; c != NULL && n < 256; c = c->next) {
        if ((c->style & WS_TABSTOP) && (c->style & WS_VISIBLE) && !(c->style & WS_DISABLED)) {
            if (c->handle == from) at = n;
            list[n++] = c;
        }
    }
    if (n == 0) return NULL;
    if (at < 0) return list[previous ? n - 1 : 0]->handle;
    return list[(at + (previous ? n - 1 : 1)) % n]->handle;
}

BOOL WINAPI IsDialogMessageW(HWND dlg, LPMSG m) {
    struct wnd *d = W(dlg);
    struct wnd *t = m ? W(m->hwnd) : NULL;
    if (d == NULL || t == NULL || !in_tree(d, t)) return FALSE;
    if (m->message == WM_KEYDOWN) {
        if (m->wParam == VK_TAB) {
            HWND next = GetNextDlgTabItem(dlg, GetFocus(), GetKeyState(VK_SHIFT) < 0);
            if (next != NULL) SetFocus(next);
            return TRUE;
        }
        if (m->wParam == VK_ESCAPE) {
            post(dlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), (LPARAM)GetDlgItem(dlg, IDCANCEL));
            return TRUE;
        }
        if (m->wParam == VK_RETURN) {
            struct wnd *f = W(GetFocus());
            if (f != NULL && f->cls->control == CTRL_BUTTON && in_tree(d, f)) {
                SendMessageW(f->handle, BM_CLICK, 0, 0);
            } else {
                struct dlg *dd = d->data;
                int id = dd != NULL && dd->def_id ? dd->def_id : IDOK;
                post(dlg, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), (LPARAM)GetDlgItem(dlg, id));
            }
            return TRUE;
        }
    }
    if (m->message == WM_CHAR && (m->wParam == '\t' || m->wParam == '\r' || m->wParam == 0x1b)) return TRUE;
    DispatchMessageW(m);
    return TRUE;
}

BOOL WINAPI IsDialogMessageA(HWND dlg, LPMSG m) { return IsDialogMessageW(dlg, m); }

LRESULT WINAPI SendDlgItemMessageW(HWND h, int id, UINT msg, WPARAM wp, LPARAM lp) {
    return SendMessageW(GetDlgItem(h, id), msg, wp, lp);
}

LRESULT WINAPI SendDlgItemMessageA(HWND h, int id, UINT msg, WPARAM wp, LPARAM lp) {
    return SendMessageA(GetDlgItem(h, id), msg, wp, lp);
}

BOOL WINAPI CheckDlgButton(HWND h, int id, UINT check) {
    return SendDlgItemMessageW(h, id, BM_SETCHECK, check, 0) == 0;
}

UINT WINAPI IsDlgButtonChecked(HWND h, int id) { return (UINT)SendDlgItemMessageW(h, id, BM_GETCHECK, 0, 0); }

BOOL WINAPI CheckRadioButton(HWND h, int first, int last, int check) {
    for (int id = first; id <= last; id++) SendDlgItemMessageW(h, id, BM_SETCHECK, id == check ? BST_CHECKED : BST_UNCHECKED, 0);
    return TRUE;
}

/* ---- Lista (ListBox) y Lista desplegable (ComboBox) ---- */

struct list {
    int count, sel, top;
    DWORD last_click;           /* Para el doble clic. */
    int last_index;
    WCHAR **text;
    LPARAM *data;
    int cap;
};

static struct list *list_of(struct wnd *w) {
    if (w->data == NULL) w->data = alloc(sizeof(struct list));
    struct list *l = w->data;
    if (l != NULL && l->cap == 0) l->sel = -1;
    return l;
}

static void list_free(struct wnd *w) {
    struct list *l = w->data;
    if (l == NULL) return;
    for (int i = 0; i < l->count; i++) release(l->text[i]);
    release(l->text);
    release(l->data);
    release(l);
    w->data = NULL;
}

static int list_insert(struct list *l, int at, LPCWSTR s, BOOL sorted) {
    if (l == NULL || l->count >= MAX_LIST_ITEMS) return LB_ERRSPACE;
    if (l->count == l->cap) {
        int cap = l->cap ? l->cap * 2 : 16;
        WCHAR **t = alloc((size_t)cap * sizeof(*t));
        LPARAM *d = alloc((size_t)cap * sizeof(*d));
        if (t == NULL || d == NULL) { release(t); release(d); return LB_ERRSPACE; }
        if (l->count) {
            CopyMemory(t, l->text, (size_t)l->count * sizeof(*t));
            CopyMemory(d, l->data, (size_t)l->count * sizeof(*d));
        }
        release(l->text);
        release(l->data);
        l->text = t;
        l->data = d;
        l->cap = cap;
    }
    if (sorted) {
        at = 0;
        while (at < l->count && CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE, l->text[at], -1, s, -1) == CSTR_LESS_THAN) at++;
    } else if (at < 0 || at > l->count) {
        at = l->count;
    }
    for (int i = l->count; i > at; i--) { l->text[i] = l->text[i - 1]; l->data[i] = l->data[i - 1]; }
    l->text[at] = dup_w(s != NULL ? s : L"");
    l->data[at] = 0;
    l->count++;
    if (l->sel >= at) l->sel++;
    return at;
}

static LRESULT list_common(struct wnd *w, struct list *l, UINT msg, WPARAM wp, LPARAM lp, BOOL combo, BOOL *handled) {
    *handled = TRUE;
    int i = (int)wp;
    switch (msg) {
    case LB_ADDSTRING: case CB_ADDSTRING:
        return list_insert(l, -1, (LPCWSTR)lp, (w->style & (combo ? CBS_SORT : LBS_SORT)) != 0);
    case LB_INSERTSTRING: case CB_INSERTSTRING:
        return list_insert(l, i, (LPCWSTR)lp, FALSE);
    case LB_DELETESTRING: case CB_DELETESTRING:
        if (i < 0 || i >= l->count) return LB_ERR;
        release(l->text[i]);
        for (int k = i; k < l->count - 1; k++) { l->text[k] = l->text[k + 1]; l->data[k] = l->data[k + 1]; }
        l->count--;
        if (l->sel == i) l->sel = -1; else if (l->sel > i) l->sel--;
        return l->count;
    case LB_RESETCONTENT: case CB_RESETCONTENT:
        for (int k = 0; k < l->count; k++) release(l->text[k]);
        l->count = 0;
        l->sel = -1;
        l->top = 0;
        return 0;
    case LB_GETCOUNT: case CB_GETCOUNT: return l->count;
    case LB_GETCURSEL: case CB_GETCURSEL: return l->sel;
    case LB_SETCURSEL: case CB_SETCURSEL:
        l->sel = (i >= 0 && i < l->count) ? i : -1;
        return l->sel;
    case LB_GETTEXTLEN: case CB_GETLBTEXTLEN:
        return (i >= 0 && i < l->count) ? wlen(l->text[i]) : LB_ERR;
    case LB_GETTEXT: case CB_GETLBTEXT:
        if (i < 0 || i >= l->count || lp == 0) return LB_ERR;
        lstrcpyW((LPWSTR)lp, l->text[i]);
        return wlen(l->text[i]);
    case LB_SETITEMDATA: case CB_SETITEMDATA:
        if (i < 0 || i >= l->count) return LB_ERR;
        l->data[i] = lp;
        return TRUE;
    case LB_GETITEMDATA: case CB_GETITEMDATA:
        return (i >= 0 && i < l->count) ? l->data[i] : LB_ERR;
    case LB_FINDSTRINGEXACT: case CB_FINDSTRINGEXACT:
        for (int k = 0; k < l->count; k++) {
            if (CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE, l->text[k], -1, (LPCWSTR)lp, -1) == CSTR_EQUAL) return k;
        }
        return LB_ERR;
    case LB_FINDSTRING: case CB_FINDSTRING: {
        int n = wlen((LPCWSTR)lp);
        for (int k = 0; k < l->count; k++) {
            if (CompareStringW(LOCALE_USER_DEFAULT, NORM_IGNORECASE, l->text[k], min(n, wlen(l->text[k])), (LPCWSTR)lp, n) == CSTR_EQUAL) return k;
        }
        return LB_ERR;
    }
    }
    *handled = FALSE;
    return 0;
}

static void notify(struct wnd *w, WORD code) {
    if (w->parent != NULL) wsend(w->parent, w->parent->ansi, WM_COMMAND, MAKEWPARAM(w->id, code), (LPARAM)w->handle);
}

static LRESULT CALLBACK listbox_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    struct wnd *w = W(h);
    if (w == NULL) return 0;
    struct list *l = list_of(w);
    if (l == NULL) return DefWindowProcW(h, msg, wp, lp);
    BOOL handled;
    LRESULT r = list_common(w, l, msg, wp, lp, FALSE, &handled);
    if (handled) {
        if (msg != LB_GETCOUNT && msg != LB_GETCURSEL && msg != LB_GETTEXT && msg != LB_GETTEXTLEN) InvalidateRect(h, NULL, TRUE);
        return r;
    }
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        FillRect(dc, &rc, GetSysColorBrush(COLOR_WINDOW));
        SetBkMode(dc, TRANSPARENT);
        int rows = max((rc.bottom - 4) / LIST_ITEM_H, 1);
        if (l->sel >= 0 && l->sel < l->top) l->top = l->sel;
        if (l->sel >= l->top + rows) l->top = l->sel - rows + 1;
        for (int k = 0; k < rows && l->top + k < l->count; k++) {
            int i = l->top + k;
            RECT ir = { 2, 2 + k * LIST_ITEM_H, rc.right - 2, 2 + (k + 1) * LIST_ITEM_H };
            BOOL s = i == l->sel;
            if (s) FillRect(dc, &ir, GetSysColorBrush(COLOR_HIGHLIGHT));
            SetTextColor(dc, GetSysColor(s ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT));
            TextOutW(dc, 6, ir.top + 1, l->text[i], wlen(l->text[i]));
        }
        FrameRect(dc, &rc, GetSysColorBrush(GetFocus() == h ? COLOR_HIGHLIGHT : COLOR_BTNSHADOW));
        EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        SetFocus(h);
        int i = l->top + ((short)HIWORD(lp) - 2) / LIST_ITEM_H;
        if (i >= 0 && i < l->count && i != l->sel) {
            l->sel = i;
            InvalidateRect(h, NULL, TRUE);
            if (w->style & LBS_NOTIFY) notify(w, LBN_SELCHANGE);
        }
        DWORD now = GetTickCount();
        if (i >= 0 && i < l->count && i == l->last_index && now - l->last_click <= GetDoubleClickTime()) {
            l->last_click = 0;
            if (w->style & LBS_NOTIFY) notify(w, LBN_DBLCLK);
        } else {
            l->last_click = now;
            l->last_index = i;
        }
        return 0;
    }
    case WM_KEYDOWN: {
        int to = l->sel;
        if (wp == VK_UP) to = max(l->sel - 1, 0);
        else if (wp == VK_DOWN) to = min(l->sel + 1, l->count - 1);
        else if (wp == VK_HOME) to = 0;
        else if (wp == VK_END) to = l->count - 1;
        else return 0;
        if (to != l->sel && to >= 0) {
            l->sel = to;
            InvalidateRect(h, NULL, TRUE);
            if (w->style & LBS_NOTIFY) notify(w, LBN_SELCHANGE);
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        int delta = (short)HIWORD(wp) > 0 ? -3 : 3;
        l->top = max(0, min(l->top + delta, l->count - 1));
        InvalidateRect(h, NULL, TRUE);
        return 0;
    }
    case WM_GETDLGCODE: return DLGC_WANTARROWS;
    case WM_NCDESTROY: list_free(w); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static LRESULT CALLBACK combo_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    struct wnd *w = W(h);
    if (w == NULL) return 0;
    struct list *l = list_of(w);
    if (l == NULL) return DefWindowProcW(h, msg, wp, lp);
    BOOL handled;
    int old = l->sel;
    /* CBS_DROPDOWN: la casilla tiene un Edit hijo donde se escribe. */
    HWND edit = (w->style & 3) == CBS_DROPDOWN ? GetDlgItem(h, COMBO_EDIT_ID) : NULL;
    LRESULT r = list_common(w, l, msg, wp, lp, TRUE, &handled);
    if (handled) {
        if (l->sel != old) {
            InvalidateRect(h, NULL, TRUE);
            if (edit != NULL && l->sel >= 0) SetWindowTextW(edit, l->text[l->sel]);
        }
        return r;
    }
    switch (msg) {
    case WM_CREATE: {
        /* En la plantilla, el alto incluye la lista desplegada: aquí se ve una línea. */
        if (w->rect.bottom - w->rect.top > 24) w->rect.bottom = w->rect.top + 24;
        if ((w->style & 3) == CBS_DROPDOWN) {
            int cw = w->rect.right - w->rect.left, ch = w->rect.bottom - w->rect.top;
            CreateWindowExW(0, L"Edit", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, max(cw - 20, 10), ch,
                            h, (HMENU)(UINT_PTR)COMBO_EDIT_ID, NULL, NULL);
        }
        return 0;
    }
    case WM_SIZE:
        if (edit != NULL) MoveWindow(edit, 0, 0, max((int)LOWORD(lp) - 20, 10), HIWORD(lp), TRUE);
        return 0;
    case WM_SETFOCUS:
        if (edit != NULL) SetFocus(edit);
        return 0;
    case WM_COMMAND:
        if (edit != NULL && (HWND)lp == edit) {
            if (HIWORD(wp) == EN_CHANGE) notify(w, CBN_EDITCHANGE);
            else if (HIWORD(wp) == EN_SETFOCUS) notify(w, CBN_SETFOCUS);
            else if (HIWORD(wp) == EN_KILLFOCUS) notify(w, CBN_KILLFOCUS);
        }
        return 0;
    case WM_SETTEXT:
        if (edit != NULL) return SetWindowTextW(edit, (LPCWSTR)lp);
        break;
    case CB_GETEDITSEL:
        return edit != NULL ? SendMessageW(edit, EM_GETSEL, wp, lp) : CB_ERR;
    case CB_SETEDITSEL:
        if (edit == NULL) return CB_ERR;
        SendMessageW(edit, EM_SETSEL, (short)LOWORD(lp), (short)HIWORD(lp));
        return TRUE;
    case CB_LIMITTEXT:
        if (edit != NULL) SendMessageW(edit, EM_LIMITTEXT, wp, 0);
        return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        FillRect(dc, &rc, GetSysColorBrush(COLOR_WINDOW));
        FrameRect(dc, &rc, GetSysColorBrush(GetFocus() == h ? COLOR_HIGHLIGHT : COLOR_BTNSHADOW));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
        int ty = (rc.bottom - 16) / 2;
        if (l->sel >= 0 && edit == NULL) {
            int k = wlen(l->text[l->sel]); /* Lo que cabe antes de la flecha. */
            while (k > 0 && MoneTextWidth(NULL, l->text[l->sel], k) > rc.right - 30) k--;
            TextOutW(dc, 5, ty, l->text[l->sel], k);
        }
        TextOutW(dc, rc.right - 16, ty, L"\u25bc", 1);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        SetFocus(h);
        if (l->count == 0) return 0;
        /* La lista se muestra como un menú debajo de la casilla. */
        HMENU m = CreatePopupMenu();
        if (m == NULL) return 0;
        for (int i = 0; i < l->count && i < 60; i++) AppendMenuW(m, MF_STRING | (i == l->sel ? MF_CHECKED : 0), (UINT_PTR)(i + 1), l->text[i]);
        RECT wr;
        GetWindowRect(h, &wr);
        notify(w, CBN_DROPDOWN);
        int pick = (int)TrackPopupMenuEx(m, TPM_RETURNCMD, wr.left, wr.bottom, h, NULL);
        DestroyMenu(m);
        if (W(h) == NULL) return 0;
        notify(w, CBN_CLOSEUP);
        if (pick > 0 && (pick - 1 != l->sel || edit != NULL)) {
            l->sel = pick - 1;
            InvalidateRect(h, NULL, TRUE);
            if (edit != NULL) SetWindowTextW(edit, l->text[l->sel]);
            notify(w, CBN_SELCHANGE);
        }
        return 0;
    }
    case WM_GETTEXT:
        if (wp == 0 || lp == 0) return 0;
        if (edit != NULL) return GetWindowTextW(edit, (LPWSTR)lp, (int)wp);
        lstrcpynW((LPWSTR)lp, l->sel >= 0 ? l->text[l->sel] : L"", (int)wp);
        return wlen((LPWSTR)lp);
    case WM_GETTEXTLENGTH:
        if (edit != NULL) return GetWindowTextLengthW(edit);
        return l->sel >= 0 ? wlen(l->text[l->sel]) : 0;
    case WM_NCDESTROY: list_free(w); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* ---- Imágenes BMP: de los recursos del programa o de un archivo ---- */

#define BMP_FILE_MAX (64u << 20)

/* Largo de la cabecera y la paleta de un DIB, o 0 si no se entiende. */
static size_t dib_prefix(const BYTE *p, size_t size) {
    if (size < sizeof(BITMAPINFOHEADER)) return 0;
    BITMAPINFOHEADER hd;
    CopyMemory(&hd, p, sizeof(hd));
    if (hd.biSize < sizeof(BITMAPINFOHEADER) || hd.biSize > size) return 0;
    size_t n = hd.biSize;
    if (hd.biCompression == BI_BITFIELDS && hd.biSize == sizeof(BITMAPINFOHEADER)) n += 12;
    if (hd.biBitCount <= 8 && hd.biBitCount > 0) {
        size_t colors = hd.biClrUsed != 0 && hd.biClrUsed < (1u << hd.biBitCount) ? hd.biClrUsed : (1u << hd.biBitCount);
        n += colors * 4;
    }
    return n <= size ? n : 0;
}

static HBITMAP bitmap_from_file(LPCWSTR path) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    HBITMAP bm = NULL;
    DWORD size = GetFileSize(f, NULL), got = 0;
    BYTE *buf = NULL;
    if (size == INVALID_FILE_SIZE || size < 14 + sizeof(BITMAPINFOHEADER) || size > BMP_FILE_MAX) goto out;
    buf = alloc(size);
    if (buf == NULL || !ReadFile(f, buf, size, &got, NULL) || got != size) goto out;
    if (buf[0] != 'B' || buf[1] != 'M') goto out;
    DWORD off = buf[10] | (buf[11] << 8) | (buf[12] << 16) | ((DWORD)buf[13] << 24);
    size_t prefix = dib_prefix(buf + 14, size - 14);
    if (prefix == 0 || off < 14 + prefix || off > size) goto out;
    /* Los puntos van justo después de la paleta, aunque el archivo deje un hueco. */
    if (off != 14 + prefix) {
        BYTE *src = buf + off, *dst = buf + 14 + prefix;
        size_t n = size - off;
        for (size_t i = 0; i < n; i++) dst[i] = src[i];
        size -= off - (DWORD)(14 + prefix);
    }
    bm = MoneBitmapFromDIB((const BITMAPINFO *)(buf + 14), size - 14);
out:
    release(buf);
    CloseHandle(f);
    return bm;
}

static HBITMAP bitmap_from_resource(HINSTANCE inst, LPCWSTR name) {
    if (inst == NULL) inst = GetModuleHandleW(NULL);
    HRSRC res = FindResourceW(inst, name, (LPCWSTR)RT_BITMAP);
    if (res == NULL) return NULL;
    DWORD size = SizeofResource(inst, res);
    const void *p = LockResource(LoadResource(inst, res));
    if (p == NULL) return NULL;
    return MoneBitmapFromDIB(p, size);
}

HBITMAP WINAPI LoadBitmapW(HINSTANCE inst, LPCWSTR name) { return bitmap_from_resource(inst, name); }

HBITMAP WINAPI LoadBitmapA(HINSTANCE inst, LPCSTR name) {
    if (IS_INTRESOURCE(name)) return LoadBitmapW(inst, (LPCWSTR)name);
    WCHAR *n = a_to_w(name);
    HBITMAP b = LoadBitmapW(inst, n);
    release(n);
    return b;
}

HANDLE WINAPI LoadImageW(HINSTANCE inst, LPCWSTR name, UINT type, int cx, int cy, UINT flags) {
    (void)cx; (void)cy;
    if (type == IMAGE_ICON) return (HANDLE)(ULONG_PTR)0x10003;
    if (type == IMAGE_CURSOR) return (HANDLE)(ULONG_PTR)0x10001;
    if (type != IMAGE_BITMAP || name == NULL) return NULL;
    if (flags & LR_LOADFROMFILE) return IS_INTRESOURCE(name) ? NULL : bitmap_from_file(name);
    return bitmap_from_resource(inst, name);
}

HANDLE WINAPI LoadImageA(HINSTANCE inst, LPCSTR name, UINT type, int cx, int cy, UINT flags) {
    if (IS_INTRESOURCE(name)) return LoadImageW(inst, (LPCWSTR)name, type, cx, cy, flags);
    WCHAR *n = a_to_w(name);
    HANDLE h = LoadImageW(inst, n, type, cx, cy, flags);
    release(n);
    return h;
}
