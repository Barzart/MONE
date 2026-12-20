/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* comctl32.dll de MONE: los "controles comunes". Aquí están la barra de
 * estado, la subclasificación de ventanas (SetWindowSubclass) y lo que
 * comparten los demás controles; la lista con columnas está en lista.c,
 * las barras de herramientas, la rebar y la ComboBoxEx en barras.c, y las
 * listas de imágenes en imagenes.c. */
#include "comctl32_int.h"
#include <prsht.h>
#include <shlwapi.h>
#include "minic.h"

HINSTANCE comctl_self;
#define self comctl_self

static void register_classes(void);

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        self = inst;
        register_classes();
        listview_register();
        bars_register();
    }
    return TRUE;
}

void WINAPI InitCommonControls(void) {}

BOOL WINAPI InitCommonControlsEx(const INITCOMMONCONTROLSEX *icc) {
    return icc != NULL && icc->dwSize == sizeof(*icc);
}

/* Versión 6.0, como la de Windows XP en adelante: los programas la miran
 * para saber qué mensajes pueden usar. */
HRESULT WINAPI DllGetVersion(DLLVERSIONINFO *info) {
    if (info == NULL || info->cbSize < sizeof(DLLVERSIONINFO)) return E_INVALIDARG;
    info->dwMajorVersion = 6;
    info->dwMinorVersion = 0;
    info->dwBuildNumber = 0;
    info->dwPlatformID = DLLVER_PLATFORM_NT;
    return S_OK;
}

/* Las hojas de propiedades (cuadros con pestañas) todavía no existen: se
 * avisa y el programa sigue como si se hubiera cancelado. */
INT_PTR WINAPI PropertySheetW(LPCPROPSHEETHEADERW h) {
    HWND owner = h != NULL ? h->hwndParent : NULL;
    MessageBoxW(owner, L"Este cuadro con pestañas todavía no está en MONE.", L"MONE", MB_OK | MB_ICONINFORMATION);
    return 0;
}

INT_PTR WINAPI PropertySheetA(LPCPROPSHEETHEADERA h) { return PropertySheetW((LPCPROPSHEETHEADERW)h); }

/* ---- Lo que comparten los controles ---- */

void *cc_alloc(size_t n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1); }

void *cc_realloc(void *p, size_t n) {
    if (p == NULL) return cc_alloc(n);
    return HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, p, n ? n : 1);
}

void cc_free(void *p) { if (p != NULL) HeapFree(GetProcessHeap(), 0, p); }

WCHAR *cc_dup(LPCWSTR s) {
    if (s == NULL || s == LPSTR_TEXTCALLBACKW) return NULL;
    int n = lstrlenW(s);
    WCHAR *d = cc_alloc(((size_t)n + 1) * sizeof(WCHAR));
    if (d != NULL) CopyMemory(d, s, ((size_t)n + 1) * sizeof(WCHAR));
    return d;
}

WCHAR *cc_dup_a(LPCSTR s) {
    if (s == NULL || s == LPSTR_TEXTCALLBACKA) return NULL;
    int n = MultiByteToWideChar(CP_ACP, 0, s, -1, NULL, 0);
    WCHAR *d = cc_alloc((size_t)(n > 0 ? n : 1) * sizeof(WCHAR));
    if (d != NULL && n > 0) MultiByteToWideChar(CP_ACP, 0, s, -1, d, n);
    return d;
}

LRESULT cc_notify(HWND h, UINT code, NMHDR *nm) {
    nm->hwndFrom = h;
    nm->idFrom = (UINT_PTR)GetDlgCtrlID(h);
    nm->code = code;
    HWND parent = GetParent(h);
    if (parent == NULL) return 0;
    return SendMessageW(parent, WM_NOTIFY, nm->idFrom, (LPARAM)nm);
}

#define BRUSHES 64
static struct { COLORREF c; HBRUSH b; } brushes[BRUSHES];

HBRUSH cc_brush(COLORREF c) {
    for (int i = 0; i < BRUSHES; i++) if (brushes[i].b != NULL && brushes[i].c == c) return brushes[i].b;
    for (int i = 0; i < BRUSHES; i++) {
        if (brushes[i].b == NULL) {
            brushes[i].b = CreateSolidBrush(c);
            brushes[i].c = c;
            return brushes[i].b;
        }
    }
    /* Lleno: se cambia el primero (raro: pocos colores en uso). */
    DeleteObject(brushes[0].b);
    brushes[0].b = CreateSolidBrush(c);
    brushes[0].c = c;
    return brushes[0].b;
}

void cc_fill(HDC dc, int l, int t, int r, int b, COLORREF c) {
    if (r <= l || b <= t) return;
    RECT rc = { l, t, r, b };
    MoneFillRect(dc, &rc, cc_brush(c));
}

/* ---- Subclasificar: cadenas de procedimientos por ventana ---- */

#define MAX_SUBCLASSED 256
#define MAX_CHAIN      8

struct link { SUBCLASSPROC proc; UINT_PTR id; DWORD_PTR data; };

struct subclassed {
    HWND h;
    WNDPROC original;
    struct link chain[MAX_CHAIN];  /* chain[n - 1] es el último puesto: va primero. */
    int n;
    int level;                     /* Quién está atendiendo el mensaje ahora (para DefSubclassProc). */
};

static struct subclassed subs[MAX_SUBCLASSED];

static struct subclassed *find_sub(HWND h) {
    for (int i = 0; i < MAX_SUBCLASSED; i++) if (subs[i].h == h && h != NULL) return &subs[i];
    return NULL;
}

static LRESULT call_level(struct subclassed *s, int level, HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    int saved = s->level;
    s->level = level;
    LRESULT r;
    if (level < 0) r = CallWindowProcW(s->original, h, msg, wp, lp);
    else r = s->chain[level].proc(h, msg, wp, lp, s->chain[level].id, s->chain[level].data);
    s->level = saved;
    return r;
}

static LRESULT CALLBACK subclass_entry(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    struct subclassed *s = find_sub(h);
    if (s == NULL) return DefWindowProcW(h, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        /* Cada procedimiento lo ve; después se borra la cadena. */
        WNDPROC original = s->original;
        LRESULT r = s->n > 0 ? call_level(s, s->n - 1, h, msg, wp, lp) : CallWindowProcW(original, h, msg, wp, lp);
        s = find_sub(h);
        if (s != NULL) { s->h = NULL; s->n = 0; }
        return r;
    }
    return call_level(s, s->n - 1, h, msg, wp, lp);
}

BOOL WINAPI SetWindowSubclass(HWND h, SUBCLASSPROC proc, UINT_PTR id, DWORD_PTR data) {
    if (h == NULL || proc == NULL || !IsWindow(h)) return FALSE;
    struct subclassed *s = find_sub(h);
    if (s == NULL) {
        for (int i = 0; i < MAX_SUBCLASSED && s == NULL; i++) if (subs[i].h == NULL) s = &subs[i];
        if (s == NULL) return FALSE;
        s->h = h;
        s->n = 0;
        s->level = -1;
        s->original = (WNDPROC)SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)subclass_entry);
    }
    for (int i = 0; i < s->n; i++) {
        if (s->chain[i].proc == proc && s->chain[i].id == id) { s->chain[i].data = data; return TRUE; }
    }
    if (s->n >= MAX_CHAIN) return FALSE;
    s->chain[s->n].proc = proc;
    s->chain[s->n].id = id;
    s->chain[s->n].data = data;
    s->n++;
    return TRUE;
}

BOOL WINAPI GetWindowSubclass(HWND h, SUBCLASSPROC proc, UINT_PTR id, DWORD_PTR *data) {
    struct subclassed *s = find_sub(h);
    for (int i = 0; s != NULL && i < s->n; i++) {
        if (s->chain[i].proc == proc && s->chain[i].id == id) {
            if (data != NULL) *data = s->chain[i].data;
            return TRUE;
        }
    }
    return FALSE;
}

BOOL WINAPI RemoveWindowSubclass(HWND h, SUBCLASSPROC proc, UINT_PTR id) {
    struct subclassed *s = find_sub(h);
    for (int i = 0; s != NULL && i < s->n; i++) {
        if (s->chain[i].proc != proc || s->chain[i].id != id) continue;
        for (int k = i; k < s->n - 1; k++) s->chain[k] = s->chain[k + 1];
        s->n--;
        if (s->level >= i) s->level--;
        if (s->n == 0 && s->level < 0) {
            SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)s->original);
            s->h = NULL;
        }
        return TRUE;
    }
    return FALSE;
}

/* El siguiente de la cadena (hacia el procedimiento original). */
LRESULT WINAPI DefSubclassProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    struct subclassed *s = find_sub(h);
    if (s == NULL) return DefWindowProcW(h, msg, wp, lp);
    return call_level(s, s->level - 1, h, msg, wp, lp);
}

/* ---- Barra de estado ---- */

#define MAX_PARTS 16

struct status {
    int nparts;
    int right[MAX_PARTS];
    WCHAR *text[MAX_PARTS];
    WCHAR *simple_text;
    BOOL simple;
    HFONT font;
};

static int height_of(struct status *s) { return MoneFontHeight(s != NULL ? s->font : NULL) + 8; }

static struct status *get_status(HWND h) { return (struct status *)GetWindowLongPtrW(h, 0); }

static void set_part_text(WCHAR **slot, LPCWSTR t) {
    if (*slot != NULL) HeapFree(GetProcessHeap(), 0, *slot);
    *slot = NULL;
    if (t == NULL) return;
    int n = lstrlenW(t);
    if (n > 1024) n = 1024;
    *slot = HeapAlloc(GetProcessHeap(), 0, ((SIZE_T)n + 1) * sizeof(WCHAR));
    if (*slot != NULL) { CopyMemory(*slot, t, (SIZE_T)n * sizeof(WCHAR)); (*slot)[n] = 0; }
}

static void part_rect(HWND h, struct status *s, int i, RECT *r) {
    GetClientRect(h, r);
    if (s->simple || s->nparts <= 1) return;
    int left = i > 0 ? s->right[i - 1] : 0, right = s->right[i];
    if (right < 0 || right > r->right) right = r->right;
    r->left = left;
    r->right = right;
}

static void paint_status(HWND h, struct status *s) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT r;
    GetClientRect(h, &r);
    HBRUSH bg = CreateSolidBrush(RGB(0xf3, 0xf4, 0xf7));
    FillRect(dc, &r, bg);
    DeleteObject(bg);
    RECT line = { r.left, r.top, r.right, r.top + 1 };
    FillRect(dc, &line, GetSysColorBrush(COLOR_BTNSHADOW));
    if (s->font) SelectObject(dc, s->font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
    int n = s->simple ? 1 : max(s->nparts, 1);
    for (int i = 0; i < n; i++) {
        RECT pr;
        part_rect(h, s, i, &pr);
        LPCWSTR t = s->simple ? s->simple_text : s->text[i];
        if (i > 0) {
            RECT sep = { pr.left, pr.top + 4, pr.left + 1, pr.bottom - 3 };
            FillRect(dc, &sep, GetSysColorBrush(COLOR_BTNSHADOW));
        }
        if (t == NULL || !t[0]) continue;
        /* Un tabulador centra lo que sigue; dos lo llevan a la derecha. */
        UINT align = DT_LEFT;
        if (t[0] == '\t') { t++; align = DT_CENTER; if (t[0] == '\t') { t++; align = DT_RIGHT; } }
        RECT tr = pr;
        tr.left += 8;
        tr.right -= 8;
        tr.top += 1;
        DrawTextW(dc, t, -1, &tr, align | DT_SINGLELINE | DT_VCENTER);
    }
    /* La esquina para cambiar el tamaño la dibuja el escritorio. */
    EndPaint(h, &ps);
}

/* Se acomoda sola abajo de su ventana madre, a todo lo ancho. */
static void fit_status(HWND h, struct status *s) {
    HWND parent = GetParent(h);
    if (parent == NULL) return;
    RECT pr;
    GetClientRect(parent, &pr);
    int hh = height_of(s);
    RECT now;
    GetWindowRect(h, &now);
    POINT p = { now.left, now.top };
    ScreenToClient(parent, &p);
    if (p.x == 0 && p.y == pr.bottom - hh && now.right - now.left == pr.right && now.bottom - now.top == hh) return;
    MoveWindow(h, 0, pr.bottom - hh, pr.right, hh, TRUE);
}

static LRESULT CALLBACK status_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    struct status *s = get_status(h);
    if (s == NULL && msg != WM_NCCREATE && msg != WM_CREATE && msg != WM_NCDESTROY) {
        s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));
        if (s == NULL) return DefWindowProcW(h, msg, wp, lp);
        s->nparts = 1;
        s->right[0] = -1;
        SetWindowLongPtrW(h, 0, (LONG_PTR)s);
        fit_status(h, s);
    }
    switch (msg) {
    case WM_NCCREATE: return TRUE;
    case WM_CREATE: {
        const CREATESTRUCTW *cs = (const CREATESTRUCTW *)lp;
        if (cs != NULL && cs->lpszName != NULL && !IS_INTRESOURCE(cs->lpszName)) {
            s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));
            if (s != NULL) {
                s->nparts = 1;
                s->right[0] = -1;
                SetWindowLongPtrW(h, 0, (LONG_PTR)s);
                set_part_text(&s->text[0], cs->lpszName);
            }
        }
        return 0;
    }
    case WM_SIZE:
        fit_status(h, s);
        return 0;
    case WM_PAINT:
        paint_status(h, s);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SETFONT:
        s->font = (HFONT)wp;
        fit_status(h, s);
        if (LOWORD(lp)) InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_GETFONT: return (LRESULT)s->font;
    case SB_SETTEXTW: case SB_SETTEXTA: {
        int part = LOBYTE(LOWORD(wp));
        WCHAR *conv = NULL;
        LPCWSTR t = (LPCWSTR)lp;
        if (msg == SB_SETTEXTA && lp != 0) {
            int n = MultiByteToWideChar(CP_ACP, 0, (LPCSTR)lp, -1, NULL, 0);
            conv = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)n * sizeof(WCHAR));
            if (conv != NULL) MultiByteToWideChar(CP_ACP, 0, (LPCSTR)lp, -1, conv, n);
            t = conv;
        }
        if (part == SB_SIMPLEID) set_part_text(&s->simple_text, t);
        else if (part < MAX_PARTS) set_part_text(&s->text[part], t);
        if (conv != NULL) HeapFree(GetProcessHeap(), 0, conv);
        InvalidateRect(h, NULL, TRUE);
        return part == SB_SIMPLEID || part < MAX_PARTS;
    }
    case SB_GETTEXTLENGTHW: {
        int part = LOBYTE(LOWORD(wp));
        LPCWSTR t = part < MAX_PARTS ? s->text[part] : NULL;
        return t != NULL ? lstrlenW(t) : 0;
    }
    case SB_GETTEXTW: {
        int part = LOBYTE(LOWORD(wp));
        LPCWSTR t = part < MAX_PARTS ? s->text[part] : NULL;
        if (lp == 0) return 0;
        lstrcpyW((LPWSTR)lp, t != NULL ? t : L"");
        return t != NULL ? lstrlenW(t) : 0;
    }
    case SB_SETPARTS: {
        int n = (int)wp;
        const int *rights = (const int *)lp;
        if (n < 1 || n > MAX_PARTS || rights == NULL) return FALSE;
        for (int i = 0; i < n; i++) s->right[i] = rights[i];
        for (int i = n; i < s->nparts; i++) set_part_text(&s->text[i], NULL);
        s->nparts = n;
        InvalidateRect(h, NULL, TRUE);
        return TRUE;
    }
    case SB_GETPARTS: {
        int n = (int)wp;
        int *out = (int *)lp;
        for (int i = 0; out != NULL && i < n && i < s->nparts; i++) out[i] = s->right[i];
        return s->nparts;
    }
    case SB_SIMPLE:
        s->simple = wp != 0;
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case SB_ISSIMPLE: return s->simple;
    case SB_GETRECT: {
        int part = (int)wp;
        if (lp == 0 || part < 0 || part >= max(s->nparts, 1)) return FALSE;
        part_rect(h, s, part, (RECT *)lp);
        return TRUE;
    }
    case SB_SETMINHEIGHT: case SB_SETICON: case SB_SETTIPTEXTW: case SB_SETBKCOLOR: return 0;
    case WM_NCDESTROY:
        if (s != NULL) {
            for (int i = 0; i < MAX_PARTS; i++) set_part_text(&s->text[i], NULL);
            set_part_text(&s->simple_text, NULL);
            HeapFree(GetProcessHeap(), 0, s);
            SetWindowLongPtrW(h, 0, 0);
        }
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

HWND WINAPI CreateStatusWindowW(LONG style, LPCWSTR text, HWND parent, UINT id) {
    return CreateWindowExW(0, STATUSCLASSNAMEW, text, (DWORD)style, 0, 0, 0, 0, parent, (HMENU)(UINT_PTR)id, self, NULL);
}

HWND WINAPI CreateStatusWindowA(LONG style, LPCSTR text, HWND parent, UINT id) {
    WCHAR t[256];
    MultiByteToWideChar(CP_ACP, 0, text != NULL ? text : "", -1, t, 256);
    t[255] = 0;
    return CreateStatusWindowW(style, t, parent, id);
}

static void register_classes(void) {
    WNDCLASSEXW wc = { sizeof(wc), CS_GLOBALCLASS | CS_HREDRAW | CS_VREDRAW, status_proc, 0, sizeof(void *), self, NULL,
                       NULL, NULL, NULL, STATUSCLASSNAMEW, NULL };
    RegisterClassExW(&wc);
}
