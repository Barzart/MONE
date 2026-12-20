/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Menús de la user32.dll de MONE: la barra de menú de una ventana, las
 * listas que se despliegan (ventanas del escritorio sin marco), los menús
 * de clic derecho (TrackPopupMenu) y los menús de los recursos. */
#define WINUSERAPI
#include <windows.h>
#include "gdi_mone.h"
#include "user32_int.h"

#define MAX_MENUS  256
#define MAX_ITEMS  64
#define MAX_DEPTH  8
#define ITEM_H     22
#define SEP_H      9
#define MENU_MAGIC 0x554e454du

struct item {
    UINT flags;          /* MF_* */
    UINT_PTR id;
    HMENU sub;
    WCHAR *text;
    ULONG_PTR data;      /* dwItemData de MENUITEMINFO. */
};

struct menu {
    DWORD magic;
    HMENU handle;
    int count;
    struct item items[MAX_ITEMS];
};

/* Una lista abierta (cada nivel de submenú es otra). */
struct open_list {
    struct wnd *win;
    struct menu *menu;
    int hover;
};

static struct menu *menus[MAX_MENUS];
static struct open_list open[MAX_DEPTH];
static int open_count;
static HWND menu_owner;        /* Recibe WM_COMMAND. */
static struct wnd *bar_owner;  /* Ventana con la barra cuya opción se abrió. */
static BOOL return_cmd;        /* TrackPopupMenu con TPM_RETURNCMD. */
static UINT_PTR chosen;

static LRESULT CALLBACK list_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp);

void menus_init(void) {
    register_builtin(L"#32768", list_proc, CTRL_MENU);
}

static struct menu *M(HMENU h) {
    ULONG_PTR v = (ULONG_PTR)h;
    if (v < 0x30000 || (v & 1) != 0) return NULL;
    v = (v - 0x30000) / 2;
    if (v >= MAX_MENUS) return NULL;
    struct menu *m = menus[v];
    return m != NULL && m->magic == MENU_MAGIC ? m : NULL;
}

static HMENU new_menu(void) {
    for (int i = 0; i < MAX_MENUS; i++) {
        if (menus[i] != NULL) continue;
        struct menu *m = alloc(sizeof(*m));
        if (m == NULL) return NULL;
        m->magic = MENU_MAGIC;
        m->handle = (HMENU)(ULONG_PTR)(0x30000 + i * 2);
        menus[i] = m;
        return m->handle;
    }
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return NULL;
}

HMENU WINAPI CreateMenu(void) { return new_menu(); }
HMENU WINAPI CreatePopupMenu(void) { return new_menu(); }
BOOL WINAPI IsMenu(HMENU h) { return M(h) != NULL; }

int menu_count(HMENU h) { struct menu *m = M(h); return m ? m->count : -1; }

static void free_menu(struct menu *m, int depth) {
    for (int i = 0; i < m->count; i++) {
        release(m->items[i].text);
        struct menu *sub = M(m->items[i].sub);
        if (sub != NULL && depth < MAX_DEPTH) free_menu(sub, depth + 1);
    }
    menus[((ULONG_PTR)m->handle - 0x30000) / 2] = NULL;
    m->magic = 0;
    release(m);
}

BOOL WINAPI DestroyMenu(HMENU h) {
    struct menu *m = M(h);
    if (m == NULL) return FALSE;
    free_menu(m, 0);
    return TRUE;
}

static BOOL insert(struct menu *m, int pos, UINT flags, UINT_PTR id, LPCWSTR text) {
    if (m == NULL || m->count >= MAX_ITEMS) return FALSE;
    if (pos < 0 || pos > m->count) pos = m->count;
    for (int i = m->count; i > pos; i--) m->items[i] = m->items[i - 1];
    struct item *it = &m->items[pos];
    ZeroMemory(it, sizeof(*it));
    it->flags = flags;
    if (flags & MF_POPUP) it->sub = (HMENU)id;
    else it->id = id;
    if (!(flags & (MF_SEPARATOR | MF_BITMAP | MF_OWNERDRAW))) it->text = dup_w(text != NULL ? text : L"");
    m->count++;
    return TRUE;
}

BOOL WINAPI AppendMenuW(HMENU h, UINT flags, UINT_PTR id, LPCWSTR text) { return insert(M(h), -1, flags, id, text); }

BOOL WINAPI AppendMenuA(HMENU h, UINT flags, UINT_PTR id, LPCSTR text) {
    BOOL string = !(flags & (MF_SEPARATOR | MF_BITMAP | MF_OWNERDRAW));
    WCHAR *t = string ? a_to_w(text) : NULL;
    BOOL ok = insert(M(h), -1, flags, id, t);
    release(t);
    return ok;
}

static int find_item(struct menu *m, UINT item, UINT flags) {
    if (m == NULL) return -1;
    if (flags & MF_BYPOSITION) return item < (UINT)m->count ? (int)item : -1;
    for (int i = 0; i < m->count; i++) if (!(m->items[i].flags & MF_POPUP) && m->items[i].id == item) return i;
    return -1;
}

BOOL WINAPI InsertMenuW(HMENU h, UINT pos, UINT flags, UINT_PTR id, LPCWSTR text) {
    struct menu *m = M(h);
    int at = (flags & MF_BYPOSITION) ? (pos == (UINT)-1 ? -1 : (int)pos) : find_item(m, pos, 0);
    return insert(m, at, flags & ~MF_BYPOSITION, id, text);
}

BOOL WINAPI DeleteMenu(HMENU h, UINT item, UINT flags) {
    struct menu *m = M(h);
    int i = find_item(m, item, flags);
    if (i < 0) return FALSE;
    struct menu *sub = M(m->items[i].sub);
    if (sub != NULL) free_menu(sub, 0);
    release(m->items[i].text);
    for (int k = i; k < m->count - 1; k++) m->items[k] = m->items[k + 1];
    m->count--;
    return TRUE;
}

BOOL WINAPI RemoveMenu(HMENU h, UINT item, UINT flags) {
    struct menu *m = M(h);
    int i = find_item(m, item, flags);
    if (i < 0) return FALSE;
    release(m->items[i].text);
    for (int k = i; k < m->count - 1; k++) m->items[k] = m->items[k + 1];
    m->count--;
    return TRUE;
}

BOOL WINAPI ModifyMenuW(HMENU h, UINT item, UINT flags, UINT_PTR id, LPCWSTR text) {
    struct menu *m = M(h);
    int i = find_item(m, item, flags);
    if (i < 0) return FALSE;
    struct item *it = &m->items[i];
    release(it->text);
    it->text = NULL;
    it->flags = flags & ~MF_BYPOSITION;
    if (flags & MF_POPUP) it->sub = (HMENU)id; else it->id = id;
    if (!(flags & (MF_SEPARATOR | MF_BITMAP | MF_OWNERDRAW))) it->text = dup_w(text != NULL ? text : L"");
    return TRUE;
}

int WINAPI GetMenuItemCount(HMENU h) { return menu_count(h); }

UINT WINAPI GetMenuItemID(HMENU h, int pos) {
    struct menu *m = M(h);
    if (m == NULL || pos < 0 || pos >= m->count || (m->items[pos].flags & MF_POPUP)) return (UINT)-1;
    return (UINT)m->items[pos].id;
}

HMENU WINAPI GetSubMenu(HMENU h, int pos) {
    struct menu *m = M(h);
    if (m == NULL || pos < 0 || pos >= m->count) return NULL;
    return (m->items[pos].flags & MF_POPUP) ? m->items[pos].sub : NULL;
}

DWORD WINAPI CheckMenuItem(HMENU h, UINT item, UINT flags) {
    struct menu *m = M(h);
    int i = find_item(m, item, flags);
    if (i < 0) return (DWORD)-1;
    DWORD old = m->items[i].flags & MF_CHECKED;
    if (flags & MF_CHECKED) m->items[i].flags |= MF_CHECKED; else m->items[i].flags &= ~MF_CHECKED;
    return old;
}

BOOL WINAPI EnableMenuItem(HMENU h, UINT item, UINT flags) {
    struct menu *m = M(h);
    int i = find_item(m, item, flags);
    if (i < 0) return -1;
    BOOL old = (m->items[i].flags & (MF_GRAYED | MF_DISABLED)) != 0;
    m->items[i].flags &= ~(MF_GRAYED | MF_DISABLED);
    m->items[i].flags |= flags & (MF_GRAYED | MF_DISABLED);
    return old ? MF_GRAYED : MF_ENABLED;
}

UINT WINAPI GetMenuState(HMENU h, UINT item, UINT flags) {
    struct menu *m = M(h);
    int i = find_item(m, item, flags);
    if (i < 0) return (UINT)-1;
    UINT st = m->items[i].flags & (MF_CHECKED | MF_GRAYED | MF_DISABLED | MF_SEPARATOR | MF_POPUP);
    if (m->items[i].flags & MF_POPUP) st |= (UINT)(menu_count(m->items[i].sub) & 0xff) << 8;
    return st;
}

int WINAPI GetMenuStringW(HMENU h, UINT item, LPWSTR buf, int n, UINT flags) {
    struct menu *m = M(h);
    int i = find_item(m, item, flags);
    if (i < 0 || m->items[i].text == NULL) return 0;
    if (buf == NULL || n <= 0) return wlen(m->items[i].text);
    lstrcpynW(buf, m->items[i].text, n);
    return wlen(buf);
}

BOOL WINAPI CheckMenuRadioItem(HMENU h, UINT first, UINT last, UINT check, UINT flags) {
    struct menu *m = M(h);
    int a = find_item(m, first, flags), b = find_item(m, last, flags), c = find_item(m, check, flags);
    if (a < 0 || b < 0 || c < 0) return FALSE;
    for (int i = a; i <= b; i++) m->items[i].flags &= ~MF_CHECKED;
    m->items[c].flags |= MF_CHECKED;
    return TRUE;
}

/* ---- MENUITEMINFO: la forma nueva de leer y cambiar opciones ---- */

static int find_info_item(struct menu *m, UINT item, BOOL by_pos) {
    if (m == NULL) return -1;
    if (by_pos) return item < (UINT)m->count ? (int)item : -1;
    for (int i = 0; i < m->count; i++) {
        if (m->items[i].id == item || ((m->items[i].flags & MF_POPUP) && (UINT_PTR)m->items[i].sub == item)) return i;
    }
    return -1;
}

/* Copia en it lo que pide info (fMask). Con MIIM_TYPE viejo, fType manda. */
static void apply_info(struct item *it, const MENUITEMINFOW *info) {
    UINT mask = info->fMask;
    if (mask & MIIM_TYPE) mask |= MIIM_FTYPE | ((info->fType & (MFT_SEPARATOR | MFT_BITMAP | MFT_OWNERDRAW)) ? 0 : MIIM_STRING);
    if (mask & MIIM_FTYPE) {
        it->flags &= ~(MF_SEPARATOR | MF_BITMAP | MF_OWNERDRAW | MFT_RADIOCHECK | MF_MENUBREAK | MF_MENUBARBREAK | MFT_RIGHTJUSTIFY);
        it->flags |= info->fType & (MF_SEPARATOR | MF_BITMAP | MF_OWNERDRAW | MFT_RADIOCHECK | MF_MENUBREAK | MF_MENUBARBREAK | MFT_RIGHTJUSTIFY);
    }
    if (mask & MIIM_STRING) {
        release(it->text);
        it->text = dup_w(info->dwTypeData != NULL ? info->dwTypeData : L"");
    }
    if (mask & MIIM_STATE) {
        it->flags &= ~(MF_CHECKED | MF_GRAYED | MF_DISABLED | MF_DEFAULT | MF_HILITE);
        it->flags |= info->fState & (MF_CHECKED | MF_GRAYED | MF_DISABLED | MF_DEFAULT | MF_HILITE);
    }
    if (mask & MIIM_ID) it->id = info->wID;
    if (mask & MIIM_SUBMENU) {
        it->sub = info->hSubMenu;
        if (it->sub != NULL) it->flags |= MF_POPUP; else it->flags &= ~MF_POPUP;
    }
    if (mask & MIIM_DATA) it->data = info->dwItemData;
}

BOOL WINAPI InsertMenuItemW(HMENU h, UINT item, BOOL by_pos, LPCMENUITEMINFOW info) {
    struct menu *m = M(h);
    if (m == NULL || info == NULL || m->count >= MAX_ITEMS) return FALSE;
    int pos = by_pos ? (item >= (UINT)m->count ? m->count : (int)item) : find_info_item(m, item, FALSE);
    if (pos < 0) pos = m->count;
    if (!insert(m, pos, MF_STRING, 0, L"")) return FALSE;
    apply_info(&m->items[pos], info);
    return TRUE;
}

BOOL WINAPI SetMenuItemInfoW(HMENU h, UINT item, BOOL by_pos, LPCMENUITEMINFOW info) {
    struct menu *m = M(h);
    int i = find_info_item(m, item, by_pos);
    if (i < 0 || info == NULL) return FALSE;
    apply_info(&m->items[i], info);
    return TRUE;
}

BOOL WINAPI GetMenuItemInfoW(HMENU h, UINT item, BOOL by_pos, LPMENUITEMINFOW info) {
    struct menu *m = M(h);
    int i = find_info_item(m, item, by_pos);
    if (i < 0 || info == NULL) return FALSE;
    struct item *it = &m->items[i];
    UINT mask = info->fMask;
    if (mask & (MIIM_FTYPE | MIIM_TYPE)) {
        info->fType = it->flags & (MF_SEPARATOR | MF_BITMAP | MF_OWNERDRAW | MFT_RADIOCHECK | MF_MENUBREAK | MF_MENUBARBREAK | MFT_RIGHTJUSTIFY);
    }
    if (mask & (MIIM_STRING | MIIM_TYPE)) {
        int n = it->text != NULL ? wlen(it->text) : 0;
        if (info->dwTypeData != NULL && info->cch > 0) {
            lstrcpynW(info->dwTypeData, it->text != NULL ? it->text : L"", (int)info->cch);
        }
        info->cch = (UINT)n;
    }
    if (mask & MIIM_STATE) info->fState = it->flags & (MF_CHECKED | MF_GRAYED | MF_DISABLED | MF_DEFAULT | MF_HILITE);
    if (mask & MIIM_ID) info->wID = (UINT)it->id;
    if (mask & MIIM_SUBMENU) info->hSubMenu = (it->flags & MF_POPUP) ? it->sub : NULL;
    if (mask & MIIM_CHECKMARKS) { info->hbmpChecked = NULL; info->hbmpUnchecked = NULL; }
    if (mask & MIIM_DATA) info->dwItemData = it->data;
    if (mask & MIIM_BITMAP) info->hbmpItem = NULL;
    return TRUE;
}

static void info_a_to_w(const MENUITEMINFOA *a, MENUITEMINFOW *w, WCHAR **text) {
    CopyMemory(w, a, sizeof(*w) < a->cbSize ? sizeof(*w) : a->cbSize);
    w->cbSize = sizeof(*w);
    *text = NULL;
    BOOL string = (a->fMask & MIIM_STRING) || ((a->fMask & MIIM_TYPE) && !(a->fType & (MFT_SEPARATOR | MFT_BITMAP | MFT_OWNERDRAW)));
    if (string) { *text = a_to_w(a->dwTypeData); w->dwTypeData = *text; }
}

BOOL WINAPI InsertMenuItemA(HMENU h, UINT item, BOOL by_pos, LPCMENUITEMINFOA info) {
    if (info == NULL) return FALSE;
    MENUITEMINFOW w; WCHAR *t;
    info_a_to_w(info, &w, &t);
    BOOL ok = InsertMenuItemW(h, item, by_pos, &w);
    release(t);
    return ok;
}

BOOL WINAPI SetMenuItemInfoA(HMENU h, UINT item, BOOL by_pos, LPCMENUITEMINFOA info) {
    if (info == NULL) return FALSE;
    MENUITEMINFOW w; WCHAR *t;
    info_a_to_w(info, &w, &t);
    BOOL ok = SetMenuItemInfoW(h, item, by_pos, &w);
    release(t);
    return ok;
}

/* ---- La barra de la ventana ---- */

HMENU WINAPI GetMenu(HWND h) { struct wnd *w = W(h); return w ? w->menu : NULL; }

BOOL WINAPI SetMenu(HWND h, HMENU menu) {
    struct wnd *w = W(h);
    if (w == NULL || w->parent != NULL || w->popup || (menu != NULL && M(menu) == NULL)) return FALSE;
    int old_h = w->menu_h;
    w->menu = menu;
    w->menu_h = menu != NULL ? MENU_BAR_H : 0;
    if (old_h != w->menu_h) { /* El área del programa crece o se achica. */
        w->rect.top += w->menu_h - old_h;
        wsend(w, w->ansi, WM_SIZE, SIZE_RESTORED,
              MAKELPARAM(w->rect.right - w->rect.left, w->rect.bottom - w->rect.top));
    }
    InvalidateRect(h, NULL, TRUE);
    return TRUE;
}

BOOL WINAPI DrawMenuBar(HWND h) {
    struct wnd *w = W(h);
    if (w == NULL || w->menu_h == 0) return FALSE;
    draw_menubar(w);
    RECT r = { 0, 0, w->bw, w->menu_h };
    present(w, &r);
    return TRUE;
}

/* Texto sin los '&' (que marcan la letra para el teclado) y sin la parte
 * de atajo (después de un tabulador). */
static void label(LPCWSTR text, WCHAR *out, int size, WCHAR *shortcut, int ssize) {
    int n = 0, k = 0;
    BOOL after_tab = FALSE;
    for (int i = 0; text != NULL && text[i] != 0; i++) {
        if (text[i] == '\t') { after_tab = TRUE; continue; }
        if (text[i] == '&' && text[i + 1] != '&') continue;
        if (text[i] == '&') i++;
        if (after_tab) { if (k + 1 < ssize) shortcut[k++] = text[i]; }
        else if (n + 1 < size) out[n++] = text[i];
    }
    out[n] = 0;
    if (shortcut != NULL && ssize > 0) shortcut[k] = 0;
}

/* Dónde va cada opción de la barra: x de inicio y de fin. */
static void bar_layout(struct menu *m, int *x0, int *x1) {
    int x = 4;
    for (int i = 0; i < m->count; i++) {
        WCHAR t[128];
        label(m->items[i].text, t, 128, NULL, 0);
        x0[i] = x;
        x += MoneTextWidth(NULL, t, -1) + 16;
        x1[i] = x;
    }
}

void draw_menubar(struct wnd *top) {
    struct menu *m = M(top->menu);
    if (m == NULL || top->bits == NULL || top->menu_h == 0) return;
    RECT clip = { 0, 0, top->bw, top->menu_h };
    HDC dc = MoneCreateDC(top->bits, top->bw, top->bh, top->bw, 0, 0, &clip);
    if (dc == NULL) return;
    HBRUSH bg = CreateSolidBrush(RGB(0xf9, 0xf9, 0xfb)), sel = CreateSolidBrush(RGB(0xcc, 0xe4, 0xf7));
    FillRect(dc, &clip, bg);
    RECT line = { 0, top->menu_h - 1, top->bw, top->menu_h };
    FillRect(dc, &line, GetSysColorBrush(COLOR_BTNFACE));
    int x0[MAX_ITEMS], x1[MAX_ITEMS];
    bar_layout(m, x0, x1);
    SetBkMode(dc, TRANSPARENT);
    for (int i = 0; i < m->count; i++) {
        if (i == top->menu_open) {
            RECT r = { x0[i], 1, x1[i], top->menu_h - 1 };
            FillRect(dc, &r, sel);
        }
        WCHAR t[128];
        label(m->items[i].text, t, 128, NULL, 0);
        SetTextColor(dc, (m->items[i].flags & (MF_GRAYED | MF_DISABLED)) ? GetSysColor(COLOR_GRAYTEXT) : RGB(0, 0, 0));
        TextOutW(dc, x0[i] + 8, 2, t, wlen(t));
    }
    DeleteObject(bg);
    DeleteObject(sel);
    MoneDeleteDC(dc);
}

/* ---- Listas desplegadas ---- */

BOOL menus_open(void) { return open_count > 0; }

static void close_from(int level) {
    while (open_count > level) {
        struct open_list *o = &open[--open_count];
        if (o->win != NULL && IsWindow(o->win->handle)) {
            o->win->data = NULL;
            DestroyWindow(o->win->handle);
        }
        o->win = NULL;
    }
    if (level == 0 && bar_owner != NULL) {
        if (IsWindow(bar_owner->handle)) {
            bar_owner->menu_open = -1;
            DrawMenuBar(bar_owner->handle);
        }
        bar_owner = NULL;
    }
}

static void list_size(struct menu *m, int *w, int *h) {
    int width = 120, height = 4;
    for (int i = 0; i < m->count; i++) {
        WCHAR t[128], k[32];
        label(m->items[i].text, t, 128, k, 32);
        int iw = MoneTextWidth(NULL, t, -1) + MoneTextWidth(NULL, k, -1) + 64;
        if (iw > width) width = iw;
        height += (m->items[i].flags & MF_SEPARATOR) ? SEP_H : ITEM_H;
    }
    *w = min(width, 600);
    *h = height;
}

static int item_at(struct menu *m, int y) {
    int top = 2;
    for (int i = 0; i < m->count; i++) {
        int h = (m->items[i].flags & MF_SEPARATOR) ? SEP_H : ITEM_H;
        if (y >= top && y < top + h) return (m->items[i].flags & MF_SEPARATOR) ? -1 : i;
        top += h;
    }
    return -1;
}

/* Abre una lista con su esquina en (x, y) de la pantalla. */
static BOOL open_list_at(struct menu *m, int x, int y, int level) {
    if (m == NULL || level >= MAX_DEPTH) return FALSE;
    close_from(level);
    int w, h;
    list_size(m, &w, &h);
    HWND hw = CreateWindowExW(WS_EX_TOOLWINDOW, L"#32768", L"Men\u00fa", WS_POPUP, x, y, w, h, NULL, NULL, NULL, NULL);
    struct wnd *win = W(hw);
    if (win == NULL) return FALSE;
    open[level].win = win;
    open[level].menu = m;
    open[level].hover = -1;
    open_count = level + 1;
    win->data = &open[level];
    ShowWindow(hw, SW_SHOW);
    return TRUE;
}

static void choose(UINT_PTR id) {
    HWND owner = menu_owner;
    close_from(0);
    if (return_cmd) {
        chosen = id;
        return;
    }
    if (owner != NULL && IsWindow(owner)) post(owner, WM_COMMAND, MAKEWPARAM(id, 0), 0);
}

static LRESULT CALLBACK list_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    struct wnd *w = W(h);
    struct open_list *o = w ? (struct open_list *)w->data : NULL;
    if (o == NULL || o->menu == NULL || M(o->menu->handle) != o->menu) return DefWindowProcW(h, msg, wp, lp);
    struct menu *m = o->menu;
    int level = (int)(o - open);
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        FillRect(dc, &r, GetSysColorBrush(COLOR_WINDOW));
        SetBkMode(dc, TRANSPARENT);
        HBRUSH sel = CreateSolidBrush(RGB(0xcc, 0xe4, 0xf7));
        int y = 2;
        for (int i = 0; i < m->count; i++) {
            struct item *it = &m->items[i];
            if (it->flags & MF_SEPARATOR) {
                RECT s = { 8, y + SEP_H / 2, r.right - 8, y + SEP_H / 2 + 1 };
                FillRect(dc, &s, GetSysColorBrush(COLOR_BTNFACE));
                y += SEP_H;
                continue;
            }
            RECT ir = { 2, y, r.right - 2, y + ITEM_H };
            BOOL gray = (it->flags & (MF_GRAYED | MF_DISABLED)) != 0;
            if (i == o->hover && !gray) FillRect(dc, &ir, sel);
            SetTextColor(dc, gray ? GetSysColor(COLOR_GRAYTEXT) : RGB(0, 0, 0));
            WCHAR t[128], k[32];
            label(it->text, t, 128, k, 32);
            if (it->flags & MF_CHECKED) TextOutW(dc, 10, y + 3, L"\u221a", 1);
            TextOutW(dc, 30, y + 3, t, wlen(t));
            if (k[0]) TextOutW(dc, r.right - 14 - MoneTextWidth(NULL, k, -1), y + 3, k, wlen(k));
            if (it->flags & MF_POPUP) TextOutW(dc, r.right - 16, y + 3, L"\u25ba", 1);
            y += ITEM_H;
        }
        DeleteObject(sel);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        int i = item_at(m, (short)HIWORD(lp));
        if (i != o->hover) {
            o->hover = i;
            InvalidateRect(h, NULL, FALSE);
            if (i >= 0 && (m->items[i].flags & MF_POPUP) && !(m->items[i].flags & (MF_GRAYED | MF_DISABLED))) {
                RECT wr;
                GetWindowRect(h, &wr);
                int y = wr.top + 2;
                for (int k = 0; k < i; k++) y += (m->items[k].flags & MF_SEPARATOR) ? SEP_H : ITEM_H;
                open_list_at(M(m->items[i].sub), wr.right - 4, y, level + 1);
            } else if (open_count > level + 1) {
                close_from(level + 1);
            }
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        int i = item_at(m, (short)HIWORD(lp));
        if (i < 0) return 0;
        struct item *it = &m->items[i];
        if (it->flags & (MF_GRAYED | MF_DISABLED | MF_POPUP)) return 0;
        choose(it->id);
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) close_from(level > 0 ? level : 0);
        else if (wp == VK_RETURN && o->hover >= 0 && !(m->items[o->hover].flags & (MF_GRAYED | MF_DISABLED | MF_POPUP))) {
            choose(m->items[o->hover].id);
        }
        return 0;
    case WM_ACTIVATE: case WM_CHAR: case WM_LBUTTONDOWN:
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* Después de cada tanda de eventos: si ya no está al frente ninguna lista
 * (se hizo clic en otro lado), se cierran todas. */
void menus_check_focus(void) {
    if (open_count == 0) return;
    HWND active = GetForegroundWindow();
    for (int i = 0; i < open_count; i++) if (open[i].win != NULL && open[i].win->handle == active) return;
    close_from(0);
}

void menubar_click(struct wnd *top, int x) {
    struct menu *m = M(top->menu);
    if (m == NULL) return;
    int x0[MAX_ITEMS], x1[MAX_ITEMS];
    bar_layout(m, x0, x1);
    for (int i = 0; i < m->count; i++) {
        if (x < x0[i] || x >= x1[i] || (m->items[i].flags & (MF_GRAYED | MF_DISABLED))) continue;
        if (top->menu_open == i && open_count > 0) { close_from(0); return; }
        wsend(top, top->ansi, WM_INITMENU, (WPARAM)top->menu, 0);
        if (!(m->items[i].flags & MF_POPUP)) { /* Opción directa en la barra. */
            post(top->handle, WM_COMMAND, MAKEWPARAM(m->items[i].id, 0), 0);
            return;
        }
        wsend(top, top->ansi, WM_INITMENUPOPUP, (WPARAM)m->items[i].sub, i);
        refresh_position(top);
        menu_owner = top->handle;
        return_cmd = FALSE;
        if (open_list_at(M(m->items[i].sub), top->rect.left + x0[i], top->rect.top, 0)) {
            bar_owner = top;
            top->menu_open = i;
            DrawMenuBar(top->handle);
        }
        return;
    }
}

BOOL WINAPI TrackPopupMenuEx(HMENU h, UINT flags, int x, int y, HWND owner, LPTPMPARAMS params) {
    (void)params;
    struct menu *m = M(h);
    if (m == NULL || W(owner) == NULL) return FALSE;
    menu_owner = owner;
    return_cmd = (flags & TPM_RETURNCMD) != 0;
    chosen = 0;
    if (!open_list_at(m, x, y, 0)) return FALSE;
    /* Hasta que se elija algo o se cierre. */
    MSG msg;
    while (open_count > 0) {
        if (!GetMessageW(&msg, NULL, 0, 0)) { PostQuitMessage((int)msg.wParam); close_from(0); break; }
        DispatchMessageW(&msg);
    }
    BOOL r = return_cmd ? (BOOL)chosen : TRUE;
    return_cmd = FALSE;
    return r;
}

BOOL WINAPI TrackPopupMenu(HMENU h, UINT flags, int x, int y, int reserved, HWND owner, const RECT *r) {
    (void)reserved; (void)r;
    return TrackPopupMenuEx(h, flags, x, y, owner, NULL);
}

BOOL WINAPI EndMenu(void) { close_from(0); return TRUE; }

/* ---- Menús de los recursos (RT_MENU) ---- */

/* Lee una lista de opciones; devuelve dónde termina o NULL si está mal. */
static const WORD *parse_items(HMENU menu, const WORD *p, const WORD *end, int depth) {
    if (depth > MAX_DEPTH) return NULL;
    for (int guard = 0; guard < MAX_ITEMS && p < end; guard++) {
        WORD flags = *p++;
        WORD id = 0;
        if (!(flags & MF_POPUP)) {
            if (p >= end) return NULL;
            id = *p++;
        }
        const WCHAR *text = (const WCHAR *)p;
        while (p < end && *p != 0) p++;
        if (p >= end) return NULL;
        p++;
        UINT f = flags & (MF_GRAYED | MF_DISABLED | MF_CHECKED | MF_POPUP | MF_MENUBARBREAK | MF_MENUBREAK);
        if (flags & MF_POPUP) {
            HMENU sub = CreatePopupMenu();
            if (sub == NULL) return NULL;
            p = parse_items(sub, p, end, depth + 1);
            if (p == NULL) { DestroyMenu(sub); return NULL; }
            AppendMenuW(menu, f, (UINT_PTR)sub, text);
        } else if (id == 0 && text[0] == 0) {
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
        } else {
            AppendMenuW(menu, f | MF_STRING, id, text);
        }
        if (flags & MF_END) return p;
    }
    return p;
}

/* Forma MENUEX (versión 1): cada opción lleva tipo, estado e id de 32
 * bits, y todo va alineado a 4 bytes desde el principio del recurso. */
static const BYTE *align4(const BYTE *base, const BYTE *p) {
    return base + (((size_t)(p - base) + 3) & ~(size_t)3);
}

static const BYTE *parse_ex(HMENU menu, const BYTE *base, const BYTE *p, const BYTE *end, int depth) {
    if (depth > MAX_DEPTH) return NULL;
    for (int guard = 0; guard < MAX_ITEMS; guard++) {
        p = align4(base, p);
        if (p + 14 > end) return NULL;
        DWORD type, state, id;
        WORD res;
        CopyMemory(&type, p, 4);
        CopyMemory(&state, p + 4, 4);
        CopyMemory(&id, p + 8, 4);
        CopyMemory(&res, p + 12, 2);
        p += 14;
        const WCHAR *text = (const WCHAR *)p;
        while (p + 1 < end && (p[0] | p[1]) != 0) p += 2;
        if (p + 1 >= end) return NULL;
        p += 2;
        MENUITEMINFOW mi;
        ZeroMemory(&mi, sizeof(mi));
        mi.cbSize = sizeof(mi);
        mi.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID;
        mi.fType = type;
        mi.fState = state;
        mi.wID = id;
        if (!(type & (MFT_SEPARATOR | MFT_BITMAP | MFT_OWNERDRAW))) {
            mi.fMask |= MIIM_STRING;
            mi.dwTypeData = (LPWSTR)text;
        }
        if (res & 0x01) {
            p = align4(base, p);
            if (p + 4 > end) return NULL;
            p += 4; /* dwHelpId */
            HMENU sub = CreatePopupMenu();
            if (sub == NULL) return NULL;
            p = parse_ex(sub, base, p, end, depth + 1);
            if (p == NULL) { DestroyMenu(sub); return NULL; }
            mi.fMask |= MIIM_SUBMENU;
            mi.hSubMenu = sub;
        }
        if (!InsertMenuItemW(menu, (UINT)menu_count(menu), TRUE, &mi)) return NULL;
        if (res & 0x80) return p;
    }
    return p;
}

static HMENU load_template(const WORD *p, size_t size) {
    if (p == NULL || size < 4) return NULL;
    HMENU menu = CreateMenu();
    if (menu == NULL) return NULL;
    BOOL ok;
    if (p[0] == 1) {
        /* MENUEX: p[1] es dónde empiezan las opciones, contado desde p + 4. */
        if (4u + p[1] > size) ok = FALSE;
        else ok = parse_ex(menu, (const BYTE *)p, (const BYTE *)p + 4 + p[1], (const BYTE *)p + size, 0) != NULL;
    } else if (p[0] == 0 && 4u + p[1] <= size) {
        ok = parse_items(menu, (const WORD *)((const BYTE *)p + 4 + p[1]), (const WORD *)((const BYTE *)p + size), 0) != NULL;
    } else {
        ok = FALSE;
    }
    if (!ok) { DestroyMenu(menu); return NULL; }
    return menu;
}

HMENU WINAPI LoadMenuIndirectW(const MENUTEMPLATEW *tpl) {
    /* Sin tamaño conocido: se confía en que el recurso esté bien (hasta 64 KiB). */
    return load_template((const WORD *)tpl, 65536);
}

HMENU load_menu_name(HINSTANCE inst, LPCWSTR name) {
    if (inst == NULL) inst = GetModuleHandleW(NULL);
    HRSRC res = FindResourceW(inst, name, (LPCWSTR)RT_MENU);
    if (res == NULL) return NULL;
    DWORD size = SizeofResource(inst, res);
    const WORD *p = LockResource(LoadResource(inst, res));
    return load_template(p, size);
}

HMENU WINAPI LoadMenuW(HINSTANCE inst, LPCWSTR name) { return load_menu_name(inst, name); }

HMENU WINAPI LoadMenuA(HINSTANCE inst, LPCSTR name) {
    if (IS_INTRESOURCE(name)) return load_menu_name(inst, (LPCWSTR)name);
    WCHAR *w = a_to_w(name);
    HMENU m = load_menu_name(inst, w);
    release(w);
    return m;
}
