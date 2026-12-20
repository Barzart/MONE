/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Ventanas de la user32.dll de MONE: clases, ventanas, mensajes, pintar y
 * los controles más comunes (botón, texto, casilla de texto). Cada ventana
 * principal tiene su imagen en la memoria del programa; al terminar de
 * pintar, la imagen se manda al escritorio del kernel (moneui.h). */
#define WINUSERAPI
#include <windows.h>
#include "gdi_mone.h"
#include "user32_int.h"

#define MAX_WINDOWS  1024
#define MAX_CLASSES  64
#define QUEUE_SIZE   512
#define MAX_TIMERS   64

int mone_msgbox_console(LPCWSTR text, LPCWSTR caption);

/* ---- Llamada al kernel ---- */

/* mone_ui(código, argumento): syscall 0x7f00 con rdx = código y r8 = arg. */
__asm__(".text\n"
        ".globl mone_ui\n"
        "mone_ui:\n"
        "    movq %rdx, %r8\n"
        "    movq %rcx, %rdx\n"
        "    movl $0x7f00, %eax\n"
        "    syscall\n"
        "    ret\n");

/* ---- Datos ---- */

static struct wclass classes[MAX_CLASSES];
static struct wnd *handles[MAX_WINDOWS];
static MSG queue[QUEUE_SIZE];
static int q_head, q_count;
static BOOL quit_posted;
static int quit_code;
static struct wnd *focus, *capture, *active_top;
static struct { BOOL used; HWND hwnd; UINT_PTR id; UINT ms; DWORD next; TIMERPROC proc; } timers[MAX_TIMERS];
static CRITICAL_SECTION lock;
static int screen_w = 1024, screen_h = 768;
static ATOM next_atom = 0xc000;
static POINT cursor;

static LRESULT CALLBACK button_proc(HWND, UINT, WPARAM, LPARAM);
static LRESULT CALLBACK static_proc(HWND, UINT, WPARAM, LPARAM);

void *alloc(size_t n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n); }
void release(void *p) { if (p != NULL) HeapFree(GetProcessHeap(), 0, p); }

int wlen(LPCWSTR s) { int n = 0; if (s != NULL) while (s[n] != 0) n++; return n; }

static BOOL same_name(LPCWSTR a, LPCWSTR b) {
    return CompareStringOrdinal(a, -1, b, -1, TRUE) == CSTR_EQUAL;
}

WCHAR *dup_w(LPCWSTR s) {
    int n = wlen(s);
    WCHAR *d = alloc((size_t)(n + 1) * sizeof(WCHAR));
    if (d != NULL && n > 0) CopyMemory(d, s, (size_t)n * sizeof(WCHAR));
    return d;
}

WCHAR *a_to_w(LPCSTR s) {
    if (s == NULL) return NULL;
    int n = MultiByteToWideChar(CP_ACP, 0, s, -1, NULL, 0);
    WCHAR *d = alloc((size_t)(n + 1) * sizeof(WCHAR));
    if (d != NULL) MultiByteToWideChar(CP_ACP, 0, s, -1, d, n);
    return d;
}

void register_builtin(LPCWSTR name, WNDPROC proc, enum control c) {
    for (int i = 0; i < MAX_CLASSES; i++) {
        if (classes[i].used) continue;
        classes[i].used = TRUE;
        classes[i].atom = next_atom++;
        lstrcpynW(classes[i].name, name, 64);
        classes[i].proc = proc;
        classes[i].control = c;
        classes[i].style = CS_GLOBALCLASS;
        classes[i].background = NULL;
        return;
    }
}

void mone_windows_init(void) {
    InitializeCriticalSection(&lock);
    register_builtin(L"Button", button_proc, CTRL_BUTTON);
    register_builtin(L"Static", static_proc, CTRL_STATIC);
    edit_init();
    menus_init();
    dialogs_init();
    struct mui_window info = { 0 };
    if (mone_ui(MUI_INFO, (ULONG_PTR)&info) == 0) {
        screen_w = info.w;
        screen_h = info.h + info.y;
    }
}

struct wnd *W(HWND h) {
    ULONG_PTR v = (ULONG_PTR)h;
    if (v < 0x10000 || (v & 1) != 0) return NULL;
    v = (v - 0x10000) / 2;
    if (v >= MAX_WINDOWS) return NULL;
    struct wnd *w = handles[v];
    return w != NULL && w->magic == WND_MAGIC ? w : NULL;
}

struct wnd *top_of(struct wnd *w) {
    while (w != NULL && w->parent != NULL) w = w->parent;
    return w;
}

/* Rectángulo de w dentro de la imagen de su ventana principal. */
RECT in_top(struct wnd *w) {
    RECT r = { 0, 0, w->rect.right - w->rect.left, w->rect.bottom - w->rect.top };
    struct wnd *p = w;
    for (; p->parent != NULL; p = p->parent) {
        OffsetRect(&r, p->rect.left, p->rect.top);
    }
    OffsetRect(&r, 0, p->menu_h); /* La barra de menú va arriba de todo. */
    return r;
}

/* Dónde quedó la ventana principal (quien usa la PC la pudo mover). */
void refresh_position(struct wnd *top) {
    if (top == NULL || top->kid == 0) return;
    struct mui_window m = { top->kid, 0, 0, 0, 0, 0, 0, 0, 0 };
    if (mone_ui(MUI_INFO, (ULONG_PTR)&m) != 0) return;
    int w = top->rect.right - top->rect.left, h = top->rect.bottom - top->rect.top;
    top->rect.left = m.x;
    top->rect.top = m.y + top->menu_h;
    top->rect.right = m.x + w;
    top->rect.bottom = top->rect.top + h;
}

/* ---- Colores del sistema ---- */

DWORD WINAPI GetSysColor(int i) {
    switch (i) {
    case COLOR_WINDOW: case COLOR_MENU: case COLOR_INFOBK: return RGB(255, 255, 255);
    case COLOR_BTNFACE: return RGB(240, 240, 240);
    case COLOR_BTNSHADOW: return RGB(160, 160, 160);
    case COLOR_BTNHIGHLIGHT: return RGB(255, 255, 255);
    case COLOR_3DDKSHADOW: return RGB(105, 105, 105);
    case COLOR_HIGHLIGHT: case COLOR_HOTLIGHT: case COLOR_ACTIVECAPTION: return RGB(0, 120, 215);
    case COLOR_HIGHLIGHTTEXT: case COLOR_CAPTIONTEXT: return RGB(255, 255, 255);
    case COLOR_GRAYTEXT: return RGB(109, 109, 109);
    case COLOR_DESKTOP: return RGB(59, 92, 196);
    case COLOR_WINDOWFRAME: return RGB(100, 100, 100);
    default: return RGB(0, 0, 0);
    }
}

HBRUSH WINAPI GetSysColorBrush(int i) {
    static HBRUSH cache[32];
    if (i < 0 || i >= 32) return NULL;
    if (cache[i] == NULL) cache[i] = CreateSolidBrush(GetSysColor(i));
    return cache[i];
}

HBRUSH real_brush(HBRUSH b) {
    ULONG_PTR v = (ULONG_PTR)b;
    if (v > 0 && v <= 32) return GetSysColorBrush((int)v - 1);
    return b;
}

int WINAPI FillRect(HDC dc, const RECT *r, HBRUSH b) { return MoneFillRect(dc, r, real_brush(b)); }

int WINAPI FrameRect(HDC dc, const RECT *r, HBRUSH b) {
    if (r == NULL) return 0;
    b = real_brush(b);
    RECT e;
    SetRect(&e, r->left, r->top, r->right, r->top + 1); MoneFillRect(dc, &e, b);
    SetRect(&e, r->left, r->bottom - 1, r->right, r->bottom); MoneFillRect(dc, &e, b);
    SetRect(&e, r->left, r->top, r->left + 1, r->bottom); MoneFillRect(dc, &e, b);
    SetRect(&e, r->right - 1, r->top, r->right, r->bottom); MoneFillRect(dc, &e, b);
    return 1;
}

int WINAPI GetSystemMetrics(int i) {
    switch (i) {
    case SM_CXSCREEN: case SM_CXFULLSCREEN: case SM_CXVIRTUALSCREEN: case SM_CXMAXIMIZED: return screen_w;
    case SM_CYSCREEN: case SM_CYVIRTUALSCREEN: return screen_h;
    case SM_CYFULLSCREEN: case SM_CYMAXIMIZED: return screen_h - 110;
    case SM_CYCAPTION: return FRAME_TOP - FRAME_BOTTOM;
    case SM_CXFRAME: case SM_CYFRAME: return 4;
    case SM_CXBORDER: case SM_CYBORDER: return 1;
    case SM_CXEDGE: case SM_CYEDGE: return 2;
    case SM_CXICON: case SM_CYICON: return 32;
    case SM_CXSMICON: case SM_CYSMICON: return 16;
    case SM_CXCURSOR: case SM_CYCURSOR: return 32;
    case SM_CXVSCROLL: case SM_CYHSCROLL: return 17;
    case SM_CXDOUBLECLK: case SM_CYDOUBLECLK: return 4;
    case SM_CMONITORS: return 1;
    case SM_MOUSEPRESENT: return 1;
    case SM_CMOUSEBUTTONS: return 3;
    default: return 0;
    }
}

BOOL WINAPI AdjustWindowRectEx(LPRECT r, DWORD style, BOOL menu, DWORD exstyle) {
    (void)exstyle;
    if (r == NULL) return FALSE;
    if (!(style & WS_CHILD) && (style & WS_CAPTION)) {
        r->left -= FRAME_X;
        r->right += FRAME_X;
        r->top -= FRAME_TOP;
        r->bottom += FRAME_BOTTOM;
    }
    if (menu) r->top -= MENU_BAR_H;
    return TRUE;
}

BOOL WINAPI AdjustWindowRect(LPRECT r, DWORD style, BOOL menu) { return AdjustWindowRectEx(r, style, menu, 0); }

/* ---- Clases ---- */

static struct wclass *find_class(LPCWSTR name, HINSTANCE inst) {
    (void)inst;
    if (name == NULL) return NULL;
    for (int i = 0; i < MAX_CLASSES; i++) {
        if (!classes[i].used) continue;
        if (IS_INTRESOURCE(name) ? classes[i].atom == (ATOM)(ULONG_PTR)name : same_name(classes[i].name, name)) {
            return &classes[i];
        }
    }
    return NULL;
}

static ATOM add_class(const WNDCLASSEXW *wc, LPCWSTR name, BOOL ansi) {
    if (wc == NULL || name == NULL || wc->lpfnWndProc == NULL) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    EnterCriticalSection(&lock);
    ATOM atom = 0;
    if (find_class(name, wc->hInstance) != NULL) {
        SetLastError(ERROR_CLASS_ALREADY_EXISTS);
    } else {
        for (int i = 0; i < MAX_CLASSES; i++) {
            if (classes[i].used) continue;
            struct wclass *c = &classes[i];
            ZeroMemory(c, sizeof(*c));
            c->used = TRUE;
            c->atom = atom = next_atom++;
            if (IS_INTRESOURCE(name)) wsprintfW(c->name, L"#%u", (UINT)(ULONG_PTR)name);
            else lstrcpynW(c->name, name, 64);
            c->proc = wc->lpfnWndProc;
            c->ansi = ansi;
            c->style = wc->style;
            c->extra = wc->cbWndExtra < 0 ? 0 : wc->cbWndExtra > 1024 ? 1024 : wc->cbWndExtra;
            c->inst = wc->hInstance;
            c->background = wc->hbrBackground;
            c->cursor = wc->hCursor;
            c->icon = wc->hIcon;
            if (wc->lpszMenuName != NULL) {
                c->menu_name = IS_INTRESOURCE(wc->lpszMenuName) ? (LPWSTR)wc->lpszMenuName : dup_w(wc->lpszMenuName);
            }
            break;
        }
        if (atom == 0) SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    }
    LeaveCriticalSection(&lock);
    return atom;
}

ATOM WINAPI RegisterClassExW(const WNDCLASSEXW *wc) {
    if (wc == NULL || wc->cbSize != sizeof(WNDCLASSEXW)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return add_class(wc, wc->lpszClassName, FALSE);
}

ATOM WINAPI RegisterClassW(const WNDCLASSW *wc) {
    if (wc == NULL) return 0;
    WNDCLASSEXW ex = { sizeof(ex), wc->style, wc->lpfnWndProc, wc->cbClsExtra, wc->cbWndExtra, wc->hInstance,
                       wc->hIcon, wc->hCursor, wc->hbrBackground, wc->lpszMenuName, wc->lpszClassName, NULL };
    return add_class(&ex, wc->lpszClassName, FALSE);
}

static ATOM class_a(const WNDCLASSEXA *wc) {
    WNDCLASSEXW ex = { sizeof(ex), wc->style, wc->lpfnWndProc, wc->cbClsExtra, wc->cbWndExtra, wc->hInstance,
                       wc->hIcon, wc->hCursor, wc->hbrBackground, NULL, NULL, NULL };
    WCHAR *menu = NULL;
    if (wc->lpszMenuName != NULL) {
        ex.lpszMenuName = IS_INTRESOURCE(wc->lpszMenuName) ? (LPCWSTR)wc->lpszMenuName : (menu = a_to_w(wc->lpszMenuName));
    }
    ATOM a;
    if (IS_INTRESOURCE(wc->lpszClassName)) {
        a = add_class(&ex, (LPCWSTR)wc->lpszClassName, TRUE);
    } else {
        WCHAR *name = a_to_w(wc->lpszClassName);
        a = add_class(&ex, name, TRUE);
        release(name);
    }
    release(menu);
    return a;
}

ATOM WINAPI RegisterClassExA(const WNDCLASSEXA *wc) {
    if (wc == NULL || wc->cbSize != sizeof(WNDCLASSEXA)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return class_a(wc);
}

ATOM WINAPI RegisterClassA(const WNDCLASSA *wc) {
    if (wc == NULL) return 0;
    WNDCLASSEXA ex = { sizeof(ex), wc->style, wc->lpfnWndProc, wc->cbClsExtra, wc->cbWndExtra, wc->hInstance,
                       wc->hIcon, wc->hCursor, wc->hbrBackground, wc->lpszMenuName, wc->lpszClassName, NULL };
    return class_a(&ex);
}

BOOL WINAPI UnregisterClassW(LPCWSTR name, HINSTANCE inst) {
    EnterCriticalSection(&lock);
    struct wclass *c = find_class(name, inst);
    if (c != NULL && c->control == CTRL_NONE) c->used = FALSE;
    LeaveCriticalSection(&lock);
    return c != NULL;
}

BOOL WINAPI UnregisterClassA(LPCSTR name, HINSTANCE inst) {
    if (IS_INTRESOURCE(name)) return UnregisterClassW((LPCWSTR)name, inst);
    WCHAR *w = a_to_w(name);
    BOOL ok = UnregisterClassW(w, inst);
    release(w);
    return ok;
}

BOOL WINAPI GetClassInfoExW(HINSTANCE inst, LPCWSTR name, LPWNDCLASSEXW out) {
    struct wclass *c = find_class(name, inst);
    if (c == NULL || out == NULL) {
        SetLastError(ERROR_CLASS_DOES_NOT_EXIST);
        return FALSE;
    }
    out->style = c->style;
    out->lpfnWndProc = c->proc;
    out->cbClsExtra = 0;
    out->cbWndExtra = c->extra;
    out->hInstance = c->inst;
    out->hIcon = c->icon;
    out->hCursor = c->cursor;
    out->hbrBackground = c->background;
    out->lpszMenuName = c->menu_name;
    out->lpszClassName = IS_INTRESOURCE(name) ? name : c->name;
    out->hIconSm = NULL;
    return c->atom;
}

BOOL WINAPI GetClassInfoW(HINSTANCE inst, LPCWSTR name, LPWNDCLASSW out) {
    WNDCLASSEXW ex;
    ZeroMemory(&ex, sizeof(ex));
    ex.cbSize = sizeof(ex);
    if (out == NULL || !GetClassInfoExW(inst, name, &ex)) return FALSE;
    out->style = ex.style;
    out->lpfnWndProc = ex.lpfnWndProc;
    out->cbClsExtra = ex.cbClsExtra;
    out->cbWndExtra = ex.cbWndExtra;
    out->hInstance = ex.hInstance;
    out->hIcon = ex.hIcon;
    out->hCursor = ex.hCursor;
    out->hbrBackground = ex.hbrBackground;
    out->lpszMenuName = ex.lpszMenuName;
    out->lpszClassName = ex.lpszClassName;
    return TRUE;
}

int WINAPI GetClassNameW(HWND h, LPWSTR buf, int n) {
    struct wnd *w = W(h);
    if (w == NULL || buf == NULL || n <= 0) return 0;
    lstrcpynW(buf, w->cls->name, n);
    return wlen(buf);
}

HCURSOR WINAPI LoadCursorW(HINSTANCE inst, LPCWSTR name) { (void)inst; (void)name; return (HCURSOR)(ULONG_PTR)0x10001; }
HCURSOR WINAPI LoadCursorA(HINSTANCE inst, LPCSTR name) { (void)inst; (void)name; return (HCURSOR)(ULONG_PTR)0x10001; }
HICON WINAPI LoadIconW(HINSTANCE inst, LPCWSTR name) { (void)inst; (void)name; return (HICON)(ULONG_PTR)0x10003; }
HICON WINAPI LoadIconA(HINSTANCE inst, LPCSTR name) { (void)inst; (void)name; return (HICON)(ULONG_PTR)0x10003; }
HCURSOR WINAPI SetCursor(HCURSOR c) { (void)c; return (HCURSOR)(ULONG_PTR)0x10001; }
BOOL WINAPI DestroyIcon(HICON i) { (void)i; return TRUE; }
/* ---- Cola de mensajes ---- */

BOOL post(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    EnterCriticalSection(&lock);
    BOOL ok = q_count < QUEUE_SIZE;
    if (ok) {
        MSG *m = &queue[(q_head + q_count) % QUEUE_SIZE];
        m->hwnd = h;
        m->message = msg;
        m->wParam = wp;
        m->lParam = lp;
        m->time = GetTickCount();
        m->pt = cursor;
        q_count++;
    }
    LeaveCriticalSection(&lock);
    return ok;
}

BOOL WINAPI PostMessageW(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (h != NULL && W(h) == NULL) { SetLastError(ERROR_INVALID_WINDOW_HANDLE); return FALSE; }
    return post(h, msg, wp, lp);
}

BOOL WINAPI PostMessageA(HWND h, UINT msg, WPARAM wp, LPARAM lp) { return PostMessageW(h, msg, wp, lp); }

BOOL WINAPI PostThreadMessageW(DWORD tid, UINT msg, WPARAM wp, LPARAM lp) { (void)tid; return post(NULL, msg, wp, lp); }

void WINAPI PostQuitMessage(int code) {
    quit_posted = TRUE;
    quit_code = code;
}

/* Llama al procedimiento de la ventana, convirtiendo el texto si la
 * ventana es de las "A" (ANSI) y quien llama usa "W", o al revés. */
static LRESULT call_proc(struct wnd *w, WNDPROC proc, BOOL from_ansi, UINT msg, WPARAM wp, LPARAM lp) {
    if (w->ansi != from_ansi && (msg == WM_SETTEXT || msg == WM_GETTEXT || msg == EM_REPLACESEL)) {
        if (msg != WM_GETTEXT) {
            if (from_ansi) {
                WCHAR *t = a_to_w((LPCSTR)lp);
                LRESULT r = CallWindowProcW(proc, w->handle, msg, wp, (LPARAM)t);
                release(t);
                return r;
            }
            int n = WideCharToMultiByte(CP_ACP, 0, (LPCWSTR)lp, -1, NULL, 0, NULL, NULL);
            char *t = alloc((size_t)n + 1);
            if (t != NULL && lp != 0) WideCharToMultiByte(CP_ACP, 0, (LPCWSTR)lp, -1, t, n, NULL, NULL);
            LRESULT r = CallWindowProcW(proc, w->handle, msg, wp, (LPARAM)t);
            release(t);
            return r;
        }
        /* WM_GETTEXT: pedir en la forma de la ventana y convertir. */
        if (wp == 0 || lp == 0) return 0;
        if (from_ansi) {
            WCHAR *t = alloc((wp + 1) * sizeof(WCHAR));
            if (t == NULL) return 0;
            CallWindowProcW(proc, w->handle, msg, wp, (LPARAM)t);
            int n = WideCharToMultiByte(CP_ACP, 0, t, -1, (LPSTR)lp, (int)wp, NULL, NULL);
            ((LPSTR)lp)[wp - 1] = 0;
            release(t);
            return n > 0 ? n - 1 : 0;
        }
        char *t = alloc(wp * 2 + 1);
        if (t == NULL) return 0;
        CallWindowProcW(proc, w->handle, msg, wp * 2, (LPARAM)t);
        int n = MultiByteToWideChar(CP_ACP, 0, t, -1, (LPWSTR)lp, (int)wp);
        ((LPWSTR)lp)[wp - 1] = 0;
        release(t);
        return n > 0 ? n - 1 : 0;
    }
    return CallWindowProcW(proc, w->handle, msg, wp, lp);
}

LRESULT WINAPI CallWindowProcW(WNDPROC proc, HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (proc == NULL) return 0;
    return proc(h, msg, wp, lp);
}

LRESULT WINAPI CallWindowProcA(WNDPROC proc, HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    return CallWindowProcW(proc, h, msg, wp, lp);
}

LRESULT wsend(struct wnd *w, BOOL ansi, UINT msg, WPARAM wp, LPARAM lp) {
    if (w == NULL || w->proc == NULL) return 0;
    return call_proc(w, w->proc, ansi, msg, wp, lp);
}

LRESULT WINAPI SendMessageW(HWND h, UINT msg, WPARAM wp, LPARAM lp) { return wsend(W(h), FALSE, msg, wp, lp); }
LRESULT WINAPI SendMessageA(HWND h, UINT msg, WPARAM wp, LPARAM lp) { return wsend(W(h), TRUE, msg, wp, lp); }

/* ---- Pintar ---- */

void present(struct wnd *top, const RECT *r) {
    if (top == NULL || top->kid == 0 || top->bits == NULL) return;
    RECT all = { 0, 0, top->bw, top->bh }, c;
    if (r == NULL) r = &all;
    if (!IntersectRect(&c, r, &all)) return;
    struct mui_present p = { top->kid, c.left, c.top, c.right - c.left, c.bottom - c.top, (ULONG)top->bw,
                             (ULONG_PTR)top->bits };
    mone_ui(MUI_PRESENT, (ULONG_PTR)&p);
}

static void invalidate_tree(struct wnd *w, BOOL erase) {
    w->invalid = TRUE;
    w->erase |= erase;
    SetRect(&w->dirty, 0, 0, w->rect.right - w->rect.left, w->rect.bottom - w->rect.top);
    for (struct wnd *c = w->child; c != NULL; c = c->next) invalidate_tree(c, erase);
}

BOOL WINAPI InvalidateRect(HWND h, const RECT *r, BOOL erase) {
    struct wnd *w = W(h);
    if (w == NULL) return h == NULL; /* NULL: todas; aquí no hace falta. */
    (void)r; /* Se vuelve a pintar toda la ventana: es simple y es rápido. */
    invalidate_tree(w, erase);
    return TRUE;
}

BOOL WINAPI InvalidateRgn(HWND h, HRGN rgn, BOOL erase) { (void)rgn; return InvalidateRect(h, NULL, erase); }

BOOL WINAPI ValidateRect(HWND h, const RECT *r) {
    (void)r;
    struct wnd *w = W(h);
    if (w == NULL) return FALSE;
    w->invalid = FALSE;
    return TRUE;
}

BOOL WINAPI RedrawWindow(HWND h, const RECT *r, HRGN rgn, UINT flags) {
    (void)rgn;
    if (flags & (RDW_INVALIDATE | RDW_ERASE)) InvalidateRect(h, r, (flags & RDW_ERASE) != 0);
    if (flags & (RDW_UPDATENOW | RDW_ERASENOW)) UpdateWindow(h);
    return TRUE;
}

static HDC dc_for(struct wnd *w) {
    struct wnd *top = top_of(w);
    if (top == NULL || top->bits == NULL) return NULL;
    RECT r = in_top(w);
    /* Una hija no pinta fuera de su madre. */
    for (struct wnd *p = w->parent; p != NULL; p = p->parent) {
        RECT pr = in_top(p);
        IntersectRect(&r, &r, &pr);
    }
    return MoneCreateDC(top->bits, top->bw, top->bh, top->bw, in_top(w).left, in_top(w).top, &r);
}

HDC WINAPI GetDC(HWND h) { return dc_for(W(h)); }
HDC WINAPI GetWindowDC(HWND h) { return dc_for(W(h)); }

int WINAPI ReleaseDC(HWND h, HDC dc) {
    struct wnd *w = W(h);
    MoneDeleteDC(dc);
    if (w != NULL) {
        RECT r = in_top(w);
        present(top_of(w), &r);
    }
    return 1;
}

HBRUSH class_brush(struct wnd *w) {
    if (w->cls != NULL && w->cls->background != NULL) return real_brush(w->cls->background);
    return NULL;
}

HDC WINAPI BeginPaint(HWND h, LPPAINTSTRUCT ps) {
    struct wnd *w = W(h);
    if (w == NULL || ps == NULL) return NULL;
    HDC dc = dc_for(w);
    ZeroMemory(ps, sizeof(*ps));
    ps->hdc = dc;
    SetRect(&ps->rcPaint, 0, 0, w->rect.right - w->rect.left, w->rect.bottom - w->rect.top);
    ps->fErase = FALSE;
    if (w->erase && dc != NULL) {
        if (wsend(w, w->ansi, WM_ERASEBKGND, (WPARAM)dc, 0) == 0) ps->fErase = TRUE;
    }
    w->erase = FALSE;
    w->invalid = FALSE;
    return dc;
}

BOOL WINAPI EndPaint(HWND h, const PAINTSTRUCT *ps) {
    struct wnd *w = W(h);
    if (ps != NULL) MoneDeleteDC(ps->hdc);
    if (w != NULL) {
        RECT r = in_top(w);
        if (w->parent == NULL && w->menu_h > 0) {
            draw_menubar(w); /* La barra también se vuelve a dibujar. */
            r.top = 0;
        }
        present(top_of(w), &r);
    }
    return TRUE;
}

BOOL WINAPI GetUpdateRect(HWND h, LPRECT r, BOOL erase) {
    (void)erase;
    struct wnd *w = W(h);
    if (w == NULL) return FALSE;
    if (r != NULL) *r = w->invalid ? w->dirty : (RECT){ 0, 0, 0, 0 };
    return w->invalid;
}

static void paint_now(struct wnd *w) {
    if (!w->invalid) return;
    if (wsend(w, w->ansi, WM_PAINT, 0, 0), w->invalid) {
        /* El programa no llamó a BeginPaint: no volver a pedirlo sin fin. */
        w->invalid = FALSE;
    }
}

BOOL WINAPI UpdateWindow(HWND h) {
    struct wnd *w = W(h);
    if (w == NULL) return FALSE;
    paint_now(w);
    for (struct wnd *c = w->child; c != NULL; c = c->next) UpdateWindow(c->handle);
    return TRUE;
}

/* La primera ventana (de cualquier nivel) que necesita WM_PAINT. */
static struct wnd *find_invalid(struct wnd *w) {
    if (w == NULL || !(w->style & WS_VISIBLE)) return NULL;
    if (w->invalid) return w;
    for (struct wnd *c = w->child; c != NULL; c = c->next) {
        struct wnd *r = find_invalid(c);
        if (r != NULL) return r;
    }
    return NULL;
}

/* ---- Ventanas ---- */

static void set_text(struct wnd *w, LPCWSTR text) {
    WCHAR *t = dup_w(text != NULL ? text : L"");
    if (t == NULL) return;
    release(w->text);
    w->text = t;
    if (w->parent == NULL && w->kid != 0) {
        struct mui_window m = { w->kid, 0, 0, 0, 0, (ULONG)min(wlen(t), MUI_MAX_TITLE), (ULONG_PTR)t, 0, 0 };
        mone_ui(MUI_SET_TITLE, (ULONG_PTR)&m);
    }
}

static HWND create(DWORD exstyle, LPCWSTR class_name, LPCWSTR title, DWORD style, int x, int y, int cw, int ch,
                   HWND parent_h, HMENU menu, HINSTANCE inst, LPVOID param, BOOL ansi) {
    struct wclass *cls = find_class(class_name, inst);
    if (cls == NULL) {
        SetLastError(ERROR_CANNOT_FIND_WND_CLASS);
        return NULL;
    }
    struct wnd *parent = W(parent_h);
    if ((style & WS_CHILD) && parent == NULL) {
        SetLastError(ERROR_TLW_WITH_WSCHILD);
        return NULL;
    }
    struct wnd *owner = NULL;
    if (!(style & WS_CHILD)) { owner = parent; parent = NULL; }
    int slot = -1;
    EnterCriticalSection(&lock);
    for (int i = 0; i < MAX_WINDOWS; i++) if (handles[i] == NULL) { slot = i; break; }
    struct wnd *w = slot >= 0 ? alloc(sizeof(*w)) : NULL;
    if (w == NULL) {
        LeaveCriticalSection(&lock);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    w->magic = WND_MAGIC;
    w->handle = (HWND)(ULONG_PTR)(0x10000 + slot * 2);
    handles[slot] = w;
    LeaveCriticalSection(&lock);
    w->cls = cls;
    w->proc = cls->proc;
    w->ansi = cls->ansi;
    w->style = style & ~WS_VISIBLE;
    w->exstyle = exstyle;
    w->parent = parent;
    w->owner = owner;
    w->inst = inst;
    w->id = (style & WS_CHILD) ? (LONG_PTR)menu : 0;
    w->extra = cls->extra > 0 ? alloc((size_t)cls->extra) : NULL;
    w->text = dup_w(title != NULL ? title : L"");
    w->font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

    if (parent == NULL) {
        /* Ventana principal: tamaño de la ventana entera (con marco) a área de adentro. */
        BOOL framed = (style & WS_CAPTION) == WS_CAPTION || !(style & WS_POPUP);
        w->popup = !framed;
        if (framed) {
            w->menu = menu != NULL ? menu : cls->menu_name != NULL ? load_menu_name(inst, cls->menu_name) : NULL;
            if (w->menu != NULL) w->menu_h = MENU_BAR_H;
        }
        w->menu_open = -1;
        int width = cw == (int)CW_USEDEFAULT ? 640 + 2 * FRAME_X : cw;
        int height = (cw == (int)CW_USEDEFAULT || ch == (int)CW_USEDEFAULT) ? 400 + FRAME_TOP + FRAME_BOTTOM + w->menu_h : ch;
        if (framed) {
            width -= 2 * FRAME_X;
            height -= FRAME_TOP + FRAME_BOTTOM;
        }
        if (width < 1) width = 1;
        if (height < w->menu_h + 1) height = w->menu_h + 1;
        struct mui_window m = { 0, MUI_AUTO_POS, MUI_AUTO_POS, width, height,
                                (ULONG)min(wlen(w->text), MUI_MAX_TITLE), (ULONG_PTR)w->text, 0, 0 };
        if (!framed) {
            m.flags = MUI_FLAG_POPUP;
            if (x != (int)CW_USEDEFAULT && y != (int)CW_USEDEFAULT) { m.x = x; m.y = y; }
        } else if (x != (int)CW_USEDEFAULT && y != (int)CW_USEDEFAULT && !(x == 0 && y == 0)) {
            m.x = x + FRAME_X;
            m.y = y + FRAME_TOP;
        }
        if (!(style & WS_THICKFRAME) && framed) m.flags |= MUI_FLAG_FIXED;
        if (mone_ui(MUI_CREATE, (ULONG_PTR)&m) != 0) {
            handles[slot] = NULL;
            release(w->text); release(w->extra); release(w);
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return NULL;
        }
        w->kid = m.id;
        SetRect(&w->rect, m.x, m.y + w->menu_h, m.x + m.w, m.y + m.h);
        w->bw = m.w;
        w->bh = m.h;
        w->bits = VirtualAlloc(NULL, (SIZE_T)m.w * (SIZE_T)m.h * 4, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (w->bits == NULL) {
            mone_ui(MUI_DESTROY, w->kid);
            handles[slot] = NULL;
            release(w->text); release(w->extra); release(w);
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return NULL;
        }
        for (int i = 0; i < m.w * m.h; i++) w->bits[i] = 0xffffff;
    } else {
        if (cw == (int)CW_USEDEFAULT) cw = 100;
        if (ch == (int)CW_USEDEFAULT) ch = 30;
        if (x == (int)CW_USEDEFAULT) x = 0;
        if (y == (int)CW_USEDEFAULT) y = 0;
        SetRect(&w->rect, x, y, x + max(cw, 0), y + max(ch, 0));
        struct wnd **link = &parent->child;
        while (*link != NULL) link = &(*link)->next;
        *link = w;
    }

    HWND h = w->handle;
    CREATESTRUCTW cs = { param, inst, menu, parent_h, ch, cw, y, x, (LONG)style, title, class_name, exstyle };
    if (!wsend(w, FALSE, WM_NCCREATE, 0, (LPARAM)&cs) || W(h) == NULL || wsend(w, FALSE, WM_CREATE, 0, (LPARAM)&cs) == -1) {
        if (W(h) != NULL) DestroyWindow(h);
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    if (W(h) == NULL) return NULL;
    wsend(w, w->ansi, WM_SIZE, SIZE_RESTORED, MAKELPARAM(w->rect.right - w->rect.left, w->rect.bottom - w->rect.top));
    wsend(w, w->ansi, WM_MOVE, 0, MAKELPARAM(w->rect.left, w->rect.top));
    if (parent != NULL && !(exstyle & WS_EX_NOPARENTNOTIFY)) {
        wsend(parent, parent->ansi, WM_PARENTNOTIFY, MAKEWPARAM(WM_CREATE, w->id), (LPARAM)h);
    }
    if (style & WS_VISIBLE) ShowWindow(h, SW_SHOW);
    (void)ansi;
    return h;
}

HWND WINAPI CreateWindowExW(DWORD ex, LPCWSTR cls, LPCWSTR title, DWORD style, int x, int y, int w, int h,
                            HWND parent, HMENU menu, HINSTANCE inst, LPVOID param) {
    return create(ex, cls, title, style, x, y, w, h, parent, menu, inst, param, FALSE);
}

HWND WINAPI CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR title, DWORD style, int x, int y, int w, int h,
                            HWND parent, HMENU menu, HINSTANCE inst, LPVOID param) {
    WCHAR *c = IS_INTRESOURCE(cls) ? (WCHAR *)cls : a_to_w(cls);
    WCHAR *t = a_to_w(title);
    HWND r = create(ex, c, t, style, x, y, w, h, parent, menu, inst, param, TRUE);
    if (!IS_INTRESOURCE(cls)) release(c);
    release(t);
    return r;
}

static void unlink_child(struct wnd *w) {
    if (w->parent == NULL) return;
    for (struct wnd **link = &w->parent->child; *link != NULL; link = &(*link)->next) {
        if (*link == w) { *link = w->next; break; }
    }
}

static void destroy_tree(struct wnd *w) {
    w->destroying = TRUE;
    wsend(w, w->ansi, WM_DESTROY, 0, 0);
    while (w->child != NULL) {
        struct wnd *c = w->child;
        w->child = c->next;
        c->parent = NULL;
        destroy_tree(c);
    }
    /* Las ventanas que esta era dueña también se van. */
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (handles[i] != NULL && handles[i]->owner == w && !handles[i]->destroying) DestroyWindow(handles[i]->handle);
    }
    wsend(w, w->ansi, WM_NCDESTROY, 0, 0);
    for (int i = 0; i < MAX_TIMERS; i++) if (timers[i].used && timers[i].hwnd == w->handle) timers[i].used = FALSE;
    if (focus == w) focus = NULL;
    if (capture == w) capture = NULL;
    if (active_top == w) active_top = NULL;
    if (w->kid != 0) mone_ui(MUI_DESTROY, w->kid);
    if (w->bits != NULL) VirtualFree(w->bits, 0, MEM_RELEASE);
    /* Los mensajes que quedaban para ella ya no van a ninguna parte. */
    EnterCriticalSection(&lock);
    for (int i = 0; i < q_count; i++) {
        MSG *m = &queue[(q_head + i) % QUEUE_SIZE];
        if (m->hwnd == w->handle) m->message = WM_NULL;
    }
    handles[((ULONG_PTR)w->handle - 0x10000) / 2] = NULL;
    LeaveCriticalSection(&lock);
    w->magic = 0;
    release(w->text);
    release(w->extra);
    release(w);
}

BOOL WINAPI DestroyWindow(HWND h) {
    struct wnd *w = W(h);
    if (w == NULL || w->destroying) { SetLastError(ERROR_INVALID_WINDOW_HANDLE); return FALSE; }
    struct wnd *parent = w->parent;
    unlink_child(w);
    destroy_tree(w);
    if (parent != NULL) InvalidateRect(parent->handle, NULL, TRUE);
    return TRUE;
}

BOOL WINAPI IsWindow(HWND h) { return W(h) != NULL; }

BOOL WINAPI IsWindowVisible(HWND h) {
    for (struct wnd *w = W(h); w != NULL; w = w->parent) if (!(w->style & WS_VISIBLE)) return FALSE;
    return W(h) != NULL;
}

BOOL WINAPI IsWindowEnabled(HWND h) { struct wnd *w = W(h); return w != NULL && !(w->style & WS_DISABLED); }

BOOL WINAPI EnableWindow(HWND h, BOOL enable) {
    struct wnd *w = W(h);
    if (w == NULL) return FALSE;
    BOOL was_disabled = (w->style & WS_DISABLED) != 0;
    if (enable) w->style &= ~WS_DISABLED; else w->style |= WS_DISABLED;
    wsend(w, w->ansi, WM_ENABLE, enable, 0);
    InvalidateRect(h, NULL, TRUE);
    return was_disabled;
}

static void activate(struct wnd *top) {
    if (top == active_top) return;
    struct wnd *old = active_top;
    active_top = top;
    if (old != NULL) wsend(old, old->ansi, WM_ACTIVATE, WA_INACTIVE, (LPARAM)(top ? top->handle : NULL));
    if (top != NULL) {
        wsend(top, top->ansi, WM_ACTIVATE, WA_ACTIVE, (LPARAM)(old ? old->handle : NULL));
        if (focus == NULL || top_of(focus) != top) SetFocus(top->handle);
    }
}

BOOL WINAPI ShowWindow(HWND h, int cmd) {
    struct wnd *w = W(h);
    if (w == NULL) return FALSE;
    BOOL was = (w->style & WS_VISIBLE) != 0;
    BOOL show = cmd != SW_HIDE && cmd != SW_MINIMIZE && cmd != SW_SHOWMINIMIZED && cmd != SW_FORCEMINIMIZE;
    if (show) w->style |= WS_VISIBLE; else w->style &= ~WS_VISIBLE;
    if (show != was) wsend(w, w->ansi, WM_SHOWWINDOW, show, 0);
    if (w->parent == NULL) {
        if (show) {
            invalidate_tree(w, TRUE);
            UpdateWindow(h); /* Que aparezca ya pintada. */
        }
        mone_ui(MUI_SHOW, (ULONG_PTR)w->kid | ((ULONG_PTR)(show ? 1 : 0) << 32));
        if (show && cmd != SW_SHOWNOACTIVATE && cmd != SW_SHOWNA) activate(w);
    } else {
        InvalidateRect(w->parent->handle, NULL, TRUE);
    }
    return was;
}

BOOL WINAPI SetForegroundWindow(HWND h) {
    struct wnd *w = top_of(W(h));
    if (w == NULL) return FALSE;
    mone_ui(MUI_SHOW, (ULONG_PTR)w->kid | ((ULONG_PTR)1 << 32));
    activate(w);
    return TRUE;
}

HWND WINAPI GetForegroundWindow(void) { return active_top ? active_top->handle : NULL; }
HWND WINAPI GetActiveWindow(void) { return active_top ? active_top->handle : NULL; }
HWND WINAPI SetActiveWindow(HWND h) { HWND old = GetActiveWindow(); SetForegroundWindow(h); return old; }
HWND WINAPI GetDesktopWindow(void) { return (HWND)(ULONG_PTR)0x10010; }

HWND WINAPI SetFocus(HWND h) {
    struct wnd *w = W(h);
    struct wnd *old = focus;
    if (w == old) return h;
    if (h != NULL && w == NULL) return NULL;
    focus = w;
    if (old != NULL) {
        wsend(old, old->ansi, WM_KILLFOCUS, (WPARAM)h, 0);
        if (old->cls->control != CTRL_NONE) InvalidateRect(old->handle, NULL, TRUE);
    }
    if (w != NULL) {
        wsend(w, w->ansi, WM_SETFOCUS, (WPARAM)(old ? old->handle : NULL), 0);
        if (w->cls->control != CTRL_NONE) InvalidateRect(h, NULL, TRUE);
    }
    return old ? old->handle : NULL;
}

HWND WINAPI GetFocus(void) { return focus ? focus->handle : NULL; }
HWND WINAPI SetCapture(HWND h) { HWND old = capture ? capture->handle : NULL; capture = W(h); return old; }
BOOL WINAPI ReleaseCapture(void) { capture = NULL; return TRUE; }
HWND WINAPI GetCapture(void) { return capture ? capture->handle : NULL; }

/* Cambiar de madre (por ejemplo, un control que una barra "rebar" toma
 * como banda). Solo entre hijas: una principal no pasa a ser hija. */
HWND WINAPI SetParent(HWND h, HWND parent_h) {
    struct wnd *w = W(h), *np = W(parent_h);
    if (w == NULL || w->parent == NULL || np == NULL || np == w) return NULL;
    for (struct wnd *p = np; p != NULL; p = p->parent) if (p == w) return NULL; /* Sin ciclos. */
    struct wnd *old = w->parent;
    unlink_child(w);
    w->next = NULL;
    w->parent = np;
    struct wnd **link = &np->child;
    while (*link != NULL) link = &(*link)->next;
    *link = w;
    InvalidateRect(old->handle, NULL, TRUE);
    InvalidateRect(np->handle, NULL, TRUE);
    return old->handle;
}

BOOL WINAPI IsZoomed(HWND h) { (void)h; return FALSE; }
BOOL WINAPI IsIconic(HWND h) { struct wnd *w = W(h); return w != NULL && w->parent == NULL && !(w->style & WS_VISIBLE); }

HWND WINAPI GetParent(HWND h) {
    struct wnd *w = W(h);
    if (w == NULL) return NULL;
    if (w->parent != NULL) return w->parent->handle;
    return w->owner ? w->owner->handle : NULL;
}

HWND WINAPI GetAncestor(HWND h, UINT flags) {
    struct wnd *w = W(h);
    if (w == NULL) return NULL;
    if (flags == GA_PARENT) return w->parent ? w->parent->handle : GetDesktopWindow();
    return top_of(w)->handle;
}

HWND WINAPI GetWindow(HWND h, UINT cmd) {
    struct wnd *w = W(h);
    if (w == NULL) return NULL;
    switch (cmd) {
    case GW_CHILD: return w->child ? w->child->handle : NULL;
    case GW_HWNDNEXT: return w->next ? w->next->handle : NULL;
    case GW_OWNER: return w->owner ? w->owner->handle : NULL;
    default: return NULL;
    }
}

HWND WINAPI GetDlgItem(HWND h, int id) {
    struct wnd *w = W(h);
    for (struct wnd *c = w ? w->child : NULL; c != NULL; c = c->next) if (c->id == id) return c->handle;
    return NULL;
}

int WINAPI GetDlgCtrlID(HWND h) { struct wnd *w = W(h); return w ? (int)w->id : 0; }

BOOL WINAPI GetClientRect(HWND h, LPRECT r) {
    struct wnd *w = W(h);
    if (w == NULL || r == NULL) return FALSE;
    SetRect(r, 0, 0, w->rect.right - w->rect.left, w->rect.bottom - w->rect.top);
    return TRUE;
}

static POINT origin(struct wnd *w) {
    POINT p = { 0, 0 };
    for (; w != NULL; w = w->parent) { p.x += w->rect.left; p.y += w->rect.top; }
    return p;
}

BOOL WINAPI GetWindowRect(HWND h, LPRECT r) {
    struct wnd *w = W(h);
    if (w == NULL || r == NULL) return FALSE;
    POINT o = origin(w);
    SetRect(r, o.x, o.y, o.x + w->rect.right - w->rect.left, o.y + w->rect.bottom - w->rect.top);
    if (w->parent == NULL && !w->popup) {
        r->left -= FRAME_X; r->right += FRAME_X; r->top -= FRAME_TOP + w->menu_h; r->bottom += FRAME_BOTTOM;
    }
    return TRUE;
}

BOOL WINAPI ClientToScreen(HWND h, LPPOINT p) {
    struct wnd *w = W(h);
    if (w == NULL || p == NULL) return FALSE;
    POINT o = origin(w);
    p->x += o.x;
    p->y += o.y;
    return TRUE;
}

BOOL WINAPI ScreenToClient(HWND h, LPPOINT p) {
    struct wnd *w = W(h);
    if (w == NULL || p == NULL) return FALSE;
    POINT o = origin(w);
    p->x -= o.x;
    p->y -= o.y;
    return TRUE;
}

int WINAPI MapWindowPoints(HWND from, HWND to, LPPOINT pts, UINT n) {
    POINT a = from ? origin(W(from)) : (POINT){ 0, 0 }, b = to ? origin(W(to)) : (POINT){ 0, 0 };
    for (UINT i = 0; i < n && pts != NULL; i++) { pts[i].x += a.x - b.x; pts[i].y += a.y - b.y; }
    return MAKELONG(a.x - b.x, a.y - b.y);
}

static BOOL pump(DWORD wait);

BOOL WINAPI MoveWindow(HWND h, int x, int y, int cw, int ch, BOOL repaint) {
    struct wnd *w = W(h);
    if (w == NULL) return FALSE;
    if (w->parent == NULL) {
        /* x, y, cw, ch son de la ventana entera (con marco), como en Windows. */
        struct mui_window m = { w->kid, x, y, cw, ch, 0, 0, 0, 0 };
        if (!w->popup) {
            m.x += FRAME_X; m.y += FRAME_TOP;
            m.w -= 2 * FRAME_X; m.h -= FRAME_TOP + FRAME_BOTTOM;
        }
        if (m.w < 1) m.w = 1;
        if (m.h < w->menu_h + 1) m.h = w->menu_h + 1;
        mone_ui(MUI_SET_RECT, (ULONG_PTR)&m);
        refresh_position(w);
        /* El nuevo tamaño llega como MUI_EV_SIZE (WM_SIZE); que se vea ya. */
        pump(0);
        if (repaint) InvalidateRect(h, NULL, TRUE);
        return TRUE;
    }
    SetRect(&w->rect, x, y, x + max(cw, 0), y + max(ch, 0));
    wsend(w, w->ansi, WM_SIZE, SIZE_RESTORED, MAKELPARAM(cw, ch));
    wsend(w, w->ansi, WM_MOVE, 0, MAKELPARAM(x, y));
    InvalidateRect(w->parent->handle, NULL, TRUE);
    return TRUE;
}

BOOL WINAPI SetWindowPos(HWND h, HWND after, int x, int y, int cw, int ch, UINT flags) {
    (void)after;
    struct wnd *w = W(h);
    if (w == NULL) return FALSE;
    if (!((flags & SWP_NOMOVE) && (flags & SWP_NOSIZE))) {
        RECT r;
        if (w->parent != NULL) r = w->rect;
        else GetWindowRect(h, &r);
        int nx = (flags & SWP_NOMOVE) ? r.left : x, ny = (flags & SWP_NOMOVE) ? r.top : y;
        int nw = (flags & SWP_NOSIZE) ? r.right - r.left : cw;
        int nh = (flags & SWP_NOSIZE) ? r.bottom - r.top : ch;
        MoveWindow(h, nx, ny, nw, nh, TRUE);
    }
    if (flags & SWP_SHOWWINDOW) ShowWindow(h, SW_SHOW);
    if (flags & SWP_HIDEWINDOW) ShowWindow(h, SW_HIDE);
    return TRUE;
}

/* ---- Texto de las ventanas ---- */

LRESULT def_text(struct wnd *w, UINT msg, WPARAM wp, LPARAM lp, BOOL ansi) {
    switch (msg) {
    case WM_SETTEXT:
        if (ansi) { WCHAR *t = a_to_w((LPCSTR)lp); set_text(w, t); release(t); }
        else set_text(w, (LPCWSTR)lp);
        return TRUE;
    case WM_GETTEXTLENGTH:
        return ansi ? WideCharToMultiByte(CP_ACP, 0, w->text, wlen(w->text), NULL, 0, NULL, NULL) : wlen(w->text);
    case WM_GETTEXT: {
        if (wp == 0 || lp == 0) return 0;
        if (ansi) {
            int n = WideCharToMultiByte(CP_ACP, 0, w->text, -1, (LPSTR)lp, (int)wp, NULL, NULL);
            ((LPSTR)lp)[wp - 1] = 0;
            return n > 0 ? lstrlenA((LPSTR)lp) : 0;
        }
        lstrcpynW((LPWSTR)lp, w->text, (int)wp);
        return wlen((LPWSTR)lp);
    }
    }
    return 0;
}

int WINAPI GetWindowTextW(HWND h, LPWSTR buf, int n) { return (int)SendMessageW(h, WM_GETTEXT, (WPARAM)n, (LPARAM)buf); }
int WINAPI GetWindowTextA(HWND h, LPSTR buf, int n) { return (int)SendMessageA(h, WM_GETTEXT, (WPARAM)n, (LPARAM)buf); }
int WINAPI GetWindowTextLengthW(HWND h) { return (int)SendMessageW(h, WM_GETTEXTLENGTH, 0, 0); }
int WINAPI GetWindowTextLengthA(HWND h) { return (int)SendMessageA(h, WM_GETTEXTLENGTH, 0, 0); }
BOOL WINAPI SetWindowTextW(HWND h, LPCWSTR t) { return (BOOL)SendMessageW(h, WM_SETTEXT, 0, (LPARAM)t); }
BOOL WINAPI SetWindowTextA(HWND h, LPCSTR t) { return (BOOL)SendMessageA(h, WM_SETTEXT, 0, (LPARAM)t); }
UINT WINAPI GetDlgItemTextW(HWND h, int id, LPWSTR buf, int n) { return (UINT)GetWindowTextW(GetDlgItem(h, id), buf, n); }
UINT WINAPI GetDlgItemTextA(HWND h, int id, LPSTR buf, int n) { return (UINT)GetWindowTextA(GetDlgItem(h, id), buf, n); }
BOOL WINAPI SetDlgItemTextW(HWND h, int id, LPCWSTR t) { return SetWindowTextW(GetDlgItem(h, id), t); }
BOOL WINAPI SetDlgItemTextA(HWND h, int id, LPCSTR t) { return SetWindowTextA(GetDlgItem(h, id), t); }

UINT WINAPI GetDlgItemInt(HWND h, int id, BOOL *ok, BOOL is_signed) {
    WCHAR buf[32];
    int n = (int)GetDlgItemTextW(h, id, buf, 32), i = 0;
    BOOL neg = FALSE;
    long long v = 0;
    if (is_signed && n > 0 && buf[0] == '-') { neg = TRUE; i = 1; }
    BOOL good = i < n;
    for (; i < n; i++) {
        if (buf[i] < '0' || buf[i] > '9' || v > 0x7fffffff) { good = FALSE; break; }
        v = v * 10 + (buf[i] - '0');
    }
    if (ok != NULL) *ok = good;
    return good ? (UINT)(neg ? -v : v) : 0;
}

BOOL WINAPI SetDlgItemInt(HWND h, int id, UINT v, BOOL is_signed) {
    WCHAR buf[16];
    wsprintfW(buf, is_signed ? L"%d" : L"%u", v);
    return SetDlgItemTextW(h, id, buf);
}

/* ---- Datos de las ventanas ---- */

static LONG_PTR get_long(HWND h, int index) {
    struct wnd *w = W(h);
    if (w == NULL) { SetLastError(ERROR_INVALID_WINDOW_HANDLE); return 0; }
    switch (index) {
    case GWLP_WNDPROC: return (LONG_PTR)w->proc;
    case GWLP_USERDATA: return w->userdata;
    case GWL_STYLE: return (LONG)w->style;
    case GWL_EXSTYLE: return (LONG)w->exstyle;
    case GWLP_ID: return w->id;
    case GWLP_HINSTANCE: return (LONG_PTR)w->inst;
    case GWLP_HWNDPARENT: return (LONG_PTR)GetParent(h);
    }
    if (index >= 0 && index + (int)sizeof(LONG_PTR) <= w->cls->extra) {
        LONG_PTR v;
        CopyMemory(&v, w->extra + index, sizeof(v));
        return v;
    }
    if (index >= 0 && index + (int)sizeof(LONG) <= w->cls->extra) {
        LONG v;
        CopyMemory(&v, w->extra + index, sizeof(v));
        return v;
    }
    SetLastError(ERROR_INVALID_INDEX);
    return 0;
}

static LONG_PTR set_long(HWND h, int index, LONG_PTR v, int size) {
    struct wnd *w = W(h);
    if (w == NULL) { SetLastError(ERROR_INVALID_WINDOW_HANDLE); return 0; }
    LONG_PTR old = get_long(h, index);
    switch (index) {
    case GWLP_WNDPROC: w->proc = (WNDPROC)v; return old;
    case GWLP_USERDATA: w->userdata = v; return old;
    case GWL_STYLE: w->style = (DWORD)v; return old;
    case GWL_EXSTYLE: w->exstyle = (DWORD)v; return old;
    case GWLP_ID: w->id = v; return old;
    case GWLP_HINSTANCE: w->inst = (HINSTANCE)v; return old;
    }
    if (index >= 0 && index + size <= w->cls->extra) {
        CopyMemory(w->extra + index, &v, (size_t)size);
        return old;
    }
    SetLastError(ERROR_INVALID_INDEX);
    return 0;
}

LONG_PTR WINAPI GetWindowLongPtrW(HWND h, int i) { return get_long(h, i); }
LONG_PTR WINAPI GetWindowLongPtrA(HWND h, int i) { return get_long(h, i); }
LONG_PTR WINAPI SetWindowLongPtrW(HWND h, int i, LONG_PTR v) { return set_long(h, i, v, sizeof(LONG_PTR)); }
LONG_PTR WINAPI SetWindowLongPtrA(HWND h, int i, LONG_PTR v) { return set_long(h, i, v, sizeof(LONG_PTR)); }
LONG WINAPI GetWindowLongW(HWND h, int i) { return (LONG)get_long(h, i); }
LONG WINAPI GetWindowLongA(HWND h, int i) { return (LONG)get_long(h, i); }
LONG WINAPI SetWindowLongW(HWND h, int i, LONG v) { return (LONG)set_long(h, i, v, sizeof(LONG)); }
LONG WINAPI SetWindowLongA(HWND h, int i, LONG v) { return (LONG)set_long(h, i, v, sizeof(LONG)); }

/* ---- Procedimiento por omisión ---- */

static LRESULT def_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp, BOOL ansi) {
    struct wnd *w = W(h);
    if (w == NULL) return 0;
    switch (msg) {
    case WM_NCCREATE: return TRUE;
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: {
        HBRUSH b = class_brush(w);
        if (b == NULL) return 0;
        RECT r;
        GetClientRect(h, &r);
        FillRect((HDC)wp, &r, b);
        return 1;
    }
    case WM_SETTEXT: case WM_GETTEXT: case WM_GETTEXTLENGTH:
        return def_text(w, msg, wp, lp, ansi);
    case WM_SETFONT: w->font = (HFONT)wp; if (lp) InvalidateRect(h, NULL, TRUE); return 0;
    case WM_GETFONT: return (LRESULT)w->font;
    case WM_SYSCOMMAND: if ((wp & 0xfff0) == SC_CLOSE) wsend(w, w->ansi, WM_CLOSE, 0, 0); return 0;
    case WM_CTLCOLORSTATIC: case WM_CTLCOLORBTN: case WM_CTLCOLOREDIT: return 0;
    case WM_MOUSEACTIVATE: return MA_ACTIVATE;
    case WM_RBUTTONUP: {
        /* Clic derecho soltado: se pide el menú contextual. */
        POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
        ClientToScreen(h, &p);
        wsend(w, ansi, WM_CONTEXTMENU, (WPARAM)h, MAKELPARAM(p.x, p.y));
        return 0;
    }
    case WM_CONTEXTMENU: case WM_MOUSEWHEEL:
        /* Lo que una hija no atiende lo ve su madre. */
        if (w->parent != NULL) return wsend(w->parent, w->parent->ansi, msg, wp, lp);
        return 0;
    case WM_SETCURSOR: return FALSE;
    case WM_GETMINMAXINFO: return 0;
    }
    return 0;
}

LRESULT WINAPI DefWindowProcW(HWND h, UINT msg, WPARAM wp, LPARAM lp) { return def_proc(h, msg, wp, lp, FALSE); }
LRESULT WINAPI DefWindowProcA(HWND h, UINT msg, WPARAM wp, LPARAM lp) { return def_proc(h, msg, wp, lp, TRUE); }

/* ---- Controles ---- */

static int text_w(HDC dc, LPCWSTR s, int n);

/* Una línea de texto en r. Sin DT_NOCLIP, nada sale de clip; con
 * DT_*_ELLIPSIS, si no cabe se corta y termina en "...". */
static void draw_text_line(HDC dc, LPCWSTR t, const RECT *r, UINT align, UINT fmt, const RECT *clip) {
    SIZE sz;
    int n = wlen(t);
    WCHAR cut[520];
    GetTextExtentPoint32W(dc, t, n, &sz);
    int width = r->right - r->left;
    if ((fmt & (DT_END_ELLIPSIS | DT_PATH_ELLIPSIS | DT_WORD_ELLIPSIS)) && sz.cx > width && n < 512) {
        int k = n;
        int dots = text_w(dc, L"...", 3);
        while (k > 0 && text_w(dc, t, k) + dots > width) k--;
        CopyMemory(cut, t, (size_t)k * sizeof(WCHAR));
        lstrcpyW(cut + k, L"...");
        t = cut;
        n = k + 3;
        GetTextExtentPoint32W(dc, t, n, &sz);
    }
    int x = r->left, y = r->top + (r->bottom - r->top - sz.cy) / 2;
    if (align == DT_CENTER) x = r->left + (r->right - r->left - sz.cx) / 2;
    else if (align == DT_RIGHT) x = r->right - sz.cx;
    if (fmt & DT_NOCLIP) TextOutW(dc, x, y, t, n);
    else ExtTextOutW(dc, x, y, ETO_CLIPPED, clip, t, (UINT)n, NULL);
}


/* El fondo de un control: lo que diga su madre con WM_CTLCOLOR*, o el de
 * la clase de la madre. */
HBRUSH control_brush(struct wnd *w, HDC dc, UINT ctl) {
    struct wnd *p = w->parent;
    if (p == NULL) return GetSysColorBrush(COLOR_BTNFACE);
    HBRUSH b = (HBRUSH)wsend(p, p->ansi, ctl, (WPARAM)dc, (LPARAM)w->handle);
    if (b != NULL) return real_brush(b);
    b = class_brush(p);
    return b != NULL ? b : GetSysColorBrush(COLOR_BTNFACE);
}

static LRESULT CALLBACK button_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    struct wnd *w = W(h);
    if (w == NULL) return 0;
    DWORD type = w->style & BS_TYPEMASK;
    BOOL check = type == BS_CHECKBOX || type == BS_AUTOCHECKBOX || type == BS_RADIOBUTTON || type == BS_AUTORADIOBUTTON;
    if (type == BS_GROUPBOX) { /* Marco con título; no recibe el mouse. */
        if (msg == WM_NCHITTEST) return HTTRANSPARENT;
        if (msg == WM_PAINT) {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT r;
            GetClientRect(h, &r);
            RECT f = { r.left, r.top + 8, r.right, r.bottom };
            FrameRect(dc, &f, GetSysColorBrush(COLOR_BTNSHADOW));
            int n = wlen(w->text);
            if (n > 0) {
                RECT t = { 8, 0, 8 + MoneTextWidth(NULL, w->text, n) + 8, 16 };
                FillRect(dc, &t, control_brush(w, dc, WM_CTLCOLORSTATIC));
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
                TextOutW(dc, 12, 0, w->text, n);
            }
            EndPaint(h, &ps);
            return 0;
        }
        if (msg == WM_SETTEXT) { LRESULT res = def_text(w, msg, wp, lp, FALSE); InvalidateRect(h, NULL, TRUE); return res; }
        return DefWindowProcW(h, msg, wp, lp);
    }
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        SetBkMode(dc, TRANSPARENT);
        BOOL disabled = (w->style & WS_DISABLED) != 0;
        if (check) {
            FillRect(dc, &r, control_brush(w, dc, WM_CTLCOLORSTATIC));
            int s = 14, top = (r.bottom - s) / 2;
            RECT box = { 0, top, s, top + s };
            COLORREF edge = GetSysColor(focus == w ? COLOR_HIGHLIGHT : COLOR_BTNSHADOW);
            if (type == BS_RADIOBUTTON || type == BS_AUTORADIOBUTTON) { /* Redondo. */
                HPEN pen = CreatePen(PS_SOLID, 1, edge);
                HGDIOBJ old_pen = SelectObject(dc, pen);
                HGDIOBJ old_brush = SelectObject(dc, GetSysColorBrush(COLOR_WINDOW));
                Ellipse(dc, box.left, box.top, box.right, box.bottom);
                if (w->checked) {
                    SelectObject(dc, GetSysColorBrush(COLOR_HIGHLIGHT));
                    SelectObject(dc, GetStockObject(NULL_PEN));
                    Ellipse(dc, 4, top + 4, s - 4, top + s - 4);
                }
                SelectObject(dc, old_brush);
                SelectObject(dc, old_pen);
                DeleteObject(pen);
            } else {
                FillRect(dc, &box, GetSysColorBrush(COLOR_WINDOW));
                FrameRect(dc, &box, GetSysColorBrush(focus == w ? COLOR_HIGHLIGHT : COLOR_BTNSHADOW));
                if (w->checked) {
                    RECT in = { 3, top + 3, s - 3, top + s - 3 };
                    FillRect(dc, &in, GetSysColorBrush(COLOR_HIGHLIGHT));
                }
            }
            RECT t = { s + 6, 0, r.right, r.bottom };
            SetTextColor(dc, GetSysColor(disabled ? COLOR_GRAYTEXT : COLOR_BTNTEXT));
            draw_text_line(dc, w->text, &t, DT_LEFT, DT_NOCLIP, NULL);
        } else {
            FillRect(dc, &r, control_brush(w, dc, WM_CTLCOLORBTN));
            HBRUSH face = CreateSolidBrush(w->pressed ? RGB(204, 228, 247) : RGB(225, 225, 225));
            RECT in = r;
            InflateRect(&in, -1, -1);
            FillRect(dc, &in, face);
            DeleteObject(face);
            BOOL strong = focus == w || type == BS_DEFPUSHBUTTON;
            FrameRect(dc, &r, GetSysColorBrush(strong || w->pressed ? COLOR_HIGHLIGHT : COLOR_BTNSHADOW));
            SetTextColor(dc, GetSysColor(disabled ? COLOR_GRAYTEXT : COLOR_BTNTEXT));
            draw_text_line(dc, w->text, &r, DT_CENTER, DT_NOCLIP, NULL);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN:
        if (w->style & WS_DISABLED) return 0;
        w->pressed = TRUE;
        SetCapture(h);
        SetFocus(h);
        InvalidateRect(h, NULL, TRUE);
        return 0;
    case WM_LBUTTONUP: {
        if (!w->pressed) return 0;
        w->pressed = FALSE;
        ReleaseCapture();
        InvalidateRect(h, NULL, TRUE);
        RECT r;
        GetClientRect(h, &r);
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        if (!PtInRect(&r, pt)) return 0;
        if (type == BS_AUTOCHECKBOX) w->checked = !w->checked;
        if (type == BS_AUTORADIOBUTTON) {
            /* Solo una del grupo queda marcada. */
            for (struct wnd *c = w->parent ? w->parent->child : NULL; c != NULL; c = c->next) {
                if (c != w && c->cls == w->cls && (c->style & BS_TYPEMASK) == BS_AUTORADIOBUTTON && c->checked) {
                    c->checked = FALSE;
                    InvalidateRect(c->handle, NULL, TRUE);
                }
            }
            w->checked = TRUE;
        }
        if (w->parent != NULL) {
            wsend(w->parent, w->parent->ansi, WM_COMMAND, MAKEWPARAM(w->id, BN_CLICKED), (LPARAM)h);
        }
        return 0;
    }
    case WM_KEYDOWN:
        if ((wp == VK_RETURN || wp == VK_SPACE) && w->parent != NULL && !(w->style & WS_DISABLED)) {
            if (type == BS_AUTOCHECKBOX) { w->checked = !w->checked; InvalidateRect(h, NULL, TRUE); }
            wsend(w->parent, w->parent->ansi, WM_COMMAND, MAKEWPARAM(w->id, BN_CLICKED), (LPARAM)h);
        }
        return 0;
    case BM_GETCHECK: return w->checked ? BST_CHECKED : BST_UNCHECKED;
    case BM_SETCHECK: w->checked = wp == BST_CHECKED; InvalidateRect(h, NULL, TRUE); return 0;
    case BM_CLICK: wsend(w->parent, w->parent ? w->parent->ansi : FALSE, WM_COMMAND, MAKEWPARAM(w->id, BN_CLICKED), (LPARAM)h); return 0;
    case WM_SETTEXT: { LRESULT r = def_text(w, msg, wp, lp, FALSE); InvalidateRect(h, NULL, TRUE); return r; }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static LRESULT CALLBACK static_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    struct wnd *w = W(h);
    if (w == NULL) return 0;
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
        HBRUSH b = control_brush(w, dc, WM_CTLCOLORSTATIC);
        FillRect(dc, &r, b);
        SetBkMode(dc, TRANSPARENT);
        DWORD a = w->style & SS_TYPEMASK;
        DrawTextW(dc, w->text, -1, &r, (a == SS_CENTER ? DT_CENTER : a == SS_RIGHT ? DT_RIGHT : DT_LEFT) | DT_WORDBREAK);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_SETTEXT: { LRESULT r = def_text(w, msg, wp, lp, FALSE); InvalidateRect(h, NULL, TRUE); return r; }
    case WM_NCHITTEST: return HTTRANSPARENT;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* ---- Texto con formato ---- */

static int text_w(HDC dc, LPCWSTR s, int n) {
    SIZE sz;
    return GetTextExtentPoint32W(dc, s, n, &sz) ? sz.cx : 0;
}

int WINAPI DrawTextW(HDC dc, LPCWSTR text, int n, LPRECT r, UINT fmt) {
    if (text == NULL || r == NULL) return 0;
    if (n < 0) n = wlen(text);
    TEXTMETRICW tm;
    int lh = GetTextMetricsW(dc, &tm) ? tm.tmHeight : 16;
    int width = max(r->right - r->left, 1);
    int y = r->top, lines = 0, heights = 0, longest = 0;
    BOOL single = (fmt & DT_SINGLELINE) != 0, wrap = !single && (fmt & DT_WORDBREAK);
    /* Partir en líneas: por \n y, con DT_WORDBREAK, por ancho (en un espacio si hay). */
    WCHAR line[512];
    int i = 0;
    while (i <= n && lines < 200) {
        int len = 0, last_space = -1, space_at = -1;
        while (i < n && len < 511) {
            WCHAR c = text[i];
            if (c == '\n' && !single) break;
            if (c == '\r' || (c == '\n' && single)) { i++; continue; }
            line[len] = c;
            if (wrap && len > 0 && text_w(dc, line, len + 1) > width) break;
            if (c == ' ') { last_space = len; space_at = i; }
            len++;
            i++;
        }
        if (wrap && i < n && text[i] != '\n' && last_space > 0) {
            len = last_space;
            i = space_at + 1;
        }
        line[len] = 0;
        if (i < n && text[i] == '\n') i++;
        int lw = text_w(dc, line, len);
        if (lw > longest) longest = lw;
        RECT lr = { r->left, y, r->right, y + lh };
        if (single && (fmt & DT_VCENTER)) { lr.top = r->top + (r->bottom - r->top - lh) / 2; lr.bottom = lr.top + lh; }
        if (single && (fmt & DT_BOTTOM)) { lr.top = r->bottom - lh; lr.bottom = r->bottom; }
        if (!(fmt & DT_CALCRECT)) draw_text_line(dc, line, &lr, (fmt & DT_CENTER) ? DT_CENTER : (fmt & DT_RIGHT) ? DT_RIGHT : DT_LEFT, fmt, r);
        y += lh;
        heights += lh;
        lines++;
        if (single || i >= n) break;
    }
    if (fmt & DT_CALCRECT) {
        r->right = r->left + longest;
        r->bottom = r->top + heights;
    }
    return heights;
}

int WINAPI DrawTextA(HDC dc, LPCSTR text, int n, LPRECT r, UINT fmt) {
    if (text == NULL) return 0;
    int len = MultiByteToWideChar(CP_ACP, 0, text, n, NULL, 0);
    WCHAR *t = alloc((size_t)(len + 1) * sizeof(WCHAR));
    if (t == NULL) return 0;
    MultiByteToWideChar(CP_ACP, 0, text, n, t, len);
    int res = DrawTextW(dc, t, len, r, fmt);
    release(t);
    return res;
}

/* ---- Temporizadores ---- */

UINT_PTR WINAPI SetTimer(HWND h, UINT_PTR id, UINT ms, TIMERPROC proc) {
    if (h != NULL && W(h) == NULL) return 0;
    if (ms < 10) ms = 10;
    int free_slot = -1;
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (timers[i].used && timers[i].hwnd == h && h != NULL && timers[i].id == id) { free_slot = i; break; }
        if (!timers[i].used && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) return 0;
    if (h == NULL) id = 0x100 + (UINT_PTR)free_slot;
    timers[free_slot].used = TRUE;
    timers[free_slot].hwnd = h;
    timers[free_slot].id = id;
    timers[free_slot].ms = ms;
    timers[free_slot].next = GetTickCount() + ms;
    timers[free_slot].proc = proc;
    return h == NULL ? id : (id == 0 ? 1 : id);
}

BOOL WINAPI KillTimer(HWND h, UINT_PTR id) {
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (timers[i].used && timers[i].hwnd == h && timers[i].id == id) { timers[i].used = FALSE; return TRUE; }
    }
    return FALSE;
}

/* Milisegundos hasta el próximo temporizador (o max_wait). */
static DWORD next_timer(DWORD max_wait) {
    DWORD now = GetTickCount(), wait = max_wait;
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (!timers[i].used) continue;
        LONG left = (LONG)(timers[i].next - now);
        if (left <= 0) return 0;
        if ((DWORD)left < wait) wait = (DWORD)left;
    }
    return wait;
}

static BOOL due_timer(MSG *m) {
    DWORD now = GetTickCount();
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (!timers[i].used || (LONG)(timers[i].next - now) > 0) continue;
        timers[i].next = now + timers[i].ms;
        ZeroMemory(m, sizeof(*m));
        m->hwnd = timers[i].hwnd;
        m->message = WM_TIMER;
        m->wParam = timers[i].id;
        m->lParam = (LPARAM)timers[i].proc;
        m->time = now;
        return TRUE;
    }
    return FALSE;
}

/* ---- Eventos del escritorio a mensajes ---- */

static struct wnd *by_kid(ULONG kid) {
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (handles[i] != NULL && handles[i]->parent == NULL && handles[i]->kid == kid) return handles[i];
    }
    return NULL;
}

/* La ventana más de adelante bajo el punto (x, y de la principal). */
static struct wnd *hit(struct wnd *w, int x, int y) {
    struct wnd *found = NULL;
    for (struct wnd *c = w->child; c != NULL; c = c->next) {
        if (!(c->style & WS_VISIBLE)) continue;
        POINT p = { x, y };
        RECT r = in_top(c);
        if (PtInRect(&r, p) && wsend(c, c->ansi, WM_NCHITTEST, 0, 0) != HTTRANSPARENT) found = c;
    }
    if (found == NULL) return w;
    return hit(found, x, y);
}

/* La ventana bajo un punto de la pantalla: primero la activa, después las
 * demás principales de este programa. */
static HWND point_in(struct wnd *t, POINT p) {
    refresh_position(t);
    int x = p.x - t->rect.left, y = p.y - (t->rect.top - t->menu_h);
    if (x < 0 || y < 0 || x >= t->bw || y >= t->bh) return NULL;
    return hit(t, x, y)->handle;
}

HWND WINAPI WindowFromPoint(POINT p) {
    HWND r = active_top != NULL ? point_in(active_top, p) : NULL;
    for (int i = 0; r == NULL && i < MAX_WINDOWS; i++) {
        struct wnd *t = handles[i];
        if (t != NULL && t->parent == NULL && t != active_top && (t->style & WS_VISIBLE)) r = point_in(t, p);
    }
    return r;
}

HWND WINAPI ChildWindowFromPointEx(HWND parent, POINT p, UINT flags) {
    struct wnd *w = W(parent);
    if (w == NULL) return NULL;
    RECT client = { 0, 0, w->rect.right - w->rect.left, w->rect.bottom - w->rect.top };
    if (!PtInRect(&client, p)) return NULL;
    struct wnd *found = NULL;
    for (struct wnd *c = w->child; c != NULL; c = c->next) {
        if ((flags & CWP_SKIPINVISIBLE) && !(c->style & WS_VISIBLE)) continue;
        if ((flags & CWP_SKIPDISABLED) && (c->style & WS_DISABLED)) continue;
        if ((flags & CWP_SKIPTRANSPARENT) && (c->exstyle & WS_EX_TRANSPARENT)) continue;
        if (PtInRect(&c->rect, p)) found = c;
    }
    return found ? found->handle : parent;
}

HWND WINAPI ChildWindowFromPoint(HWND parent, POINT p) { return ChildWindowFromPointEx(parent, p, CWP_ALL); }

/* Teclas apretadas (bit 0x80) y alternadas (bit 1), para GetKeyState. */
static BYTE keystate[256];

static void set_mod(UINT vk, UINT left, BOOL on) {
    BYTE v = on ? 0x80 : 0;
    keystate[vk] = (BYTE)((keystate[vk] & 1) | v);
    keystate[left] = (BYTE)((keystate[left] & 1) | v);
}

static void set_modifiers(ULONG mods) {
    set_mod(VK_SHIFT, VK_LSHIFT, (mods & MUI_MOD_SHIFT) != 0);
    set_mod(VK_CONTROL, VK_LCONTROL, (mods & MUI_MOD_CTRL) != 0);
    set_mod(VK_MENU, VK_LMENU, (mods & (MUI_MOD_ALT | MUI_MOD_ALTGR)) != 0);
    set_mod(VK_LWIN, VK_LWIN, (mods & MUI_MOD_MONE) != 0);
}

static WPARAM mk_keys(ULONG buttons) {
    WPARAM k = 0;
    keystate[VK_LBUTTON] = (buttons & MUI_BUTTON_LEFT) ? 0x80 : 0;
    keystate[VK_RBUTTON] = (buttons & MUI_BUTTON_RIGHT) ? 0x80 : 0;
    keystate[VK_MBUTTON] = (buttons & MUI_BUTTON_MIDDLE) ? 0x80 : 0;
    if (keystate[VK_SHIFT] & 0x80) k |= MK_SHIFT;
    if (keystate[VK_CONTROL] & 0x80) k |= MK_CONTROL;
    if (buttons & MUI_BUTTON_LEFT) k |= MK_LBUTTON;
    if (buttons & MUI_BUTTON_RIGHT) k |= MK_RBUTTON;
    if (buttons & MUI_BUTTON_MIDDLE) k |= MK_MBUTTON;
    return k;
}

static void translate(const struct mui_event *e) {
    struct wnd *top = by_kid(e->id);
    if (top == NULL) return;
    switch (e->type) {
    case MUI_EV_MOVE: case MUI_EV_DOWN: case MUI_EV_UP: {
        if (e->type == MUI_EV_DOWN) refresh_position(top);
        cursor.x = top->rect.left + e->x;
        cursor.y = top->rect.top - top->menu_h + e->y;
        if (e->y < top->menu_h && capture == NULL) { /* La barra de menú. */
            if (e->type == MUI_EV_DOWN && e->code == MUI_BUTTON_LEFT) menubar_click(top, e->x);
            break;
        }
        struct wnd *t = capture != NULL && top_of(capture) == top ? capture : hit(top, e->x, e->y);
        if (t->style & WS_DISABLED) t = top;
        RECT r = in_top(t);
        LPARAM lp = MAKELPARAM(e->x - r.left, e->y - r.top);
        UINT msg = WM_MOUSEMOVE;
        if (e->type == MUI_EV_DOWN) {
            msg = e->code == MUI_BUTTON_LEFT ? WM_LBUTTONDOWN : e->code == MUI_BUTTON_RIGHT ? WM_RBUTTONDOWN : WM_MBUTTONDOWN;
            /* Doble clic: dos clics seguidos y cerca, en una ventana cuya
             * clase lo pide (CS_DBLCLKS). */
            static HWND last_h;
            static UINT last_msg;
            static DWORD last_time;
            static POINT last_at;
            DWORD now = GetTickCount();
            if (t->handle == last_h && msg == last_msg && now - last_time <= GetDoubleClickTime()
                && cursor.x - last_at.x <= 4 && last_at.x - cursor.x <= 4 && cursor.y - last_at.y <= 4 && last_at.y - cursor.y <= 4 && (t->cls->style & CS_DBLCLKS)) {
                msg = msg == WM_LBUTTONDOWN ? WM_LBUTTONDBLCLK : msg == WM_RBUTTONDOWN ? WM_RBUTTONDBLCLK : WM_MBUTTONDBLCLK;
                last_h = NULL;
            } else {
                last_h = t->handle;
                last_msg = msg;
                last_time = now;
                last_at = cursor;
            }
        } else if (e->type == MUI_EV_UP) {
            msg = e->code == MUI_BUTTON_LEFT ? WM_LBUTTONUP : e->code == MUI_BUTTON_RIGHT ? WM_RBUTTONUP : WM_MBUTTONUP;
        }
        post(t->handle, msg, mk_keys(e->buttons), lp);
        break;
    }
    case MUI_EV_KEY: case MUI_EV_KEYUP: {
        struct wnd *t = focus != NULL && top_of(focus) == top ? focus : top;
        BOOL down = e->type == MUI_EV_KEY;
        UINT vk = e->code & 0xff;
        set_modifiers(e->buttons);
        if (down) keystate[vk] = (BYTE)(0x80 | ((keystate[vk] & 1) ^ 1));
        else keystate[vk] &= 1;
        /* Alt (Opción) sin Ctrl: teclas "de sistema", como en Windows. */
        BOOL sys = (e->buttons & MUI_MOD_ALT) && !(e->buttons & MUI_MOD_CTRL);
        UINT msg = down ? (sys ? WM_SYSKEYDOWN : WM_KEYDOWN) : (sys || vk == VK_MENU ? WM_SYSKEYUP : WM_KEYUP);
        LPARAM lp = down ? 1 : (LPARAM)0xc0000001;
        if (sys) lp |= 1 << 29;
        post(t->handle, msg, vk, lp);
        break;
    }
    case MUI_EV_CHAR: {
        struct wnd *t = focus != NULL && top_of(focus) == top ? focus : top;
        ULONG c = e->code;
        if (c >= 0x10000) { /* Fuera del BMP: dos mitades, como en Windows. */
            c -= 0x10000;
            post(t->handle, WM_CHAR, 0xd800 + (c >> 10), 1);
            post(t->handle, WM_CHAR, 0xdc00 + (c & 0x3ff), 1);
        } else {
            post(t->handle, WM_CHAR, c, 1);
        }
        break;
    }
    case MUI_EV_CLOSE:
        post(top->handle, WM_SYSCOMMAND, SC_CLOSE, 0);
        break;
    case MUI_EV_SIZE: {
        /* Quien usa la PC cambió el tamaño: imagen nueva del tamaño nuevo. */
        int nw = e->x, nh = e->y;
        if (nw <= 0 || nh <= 0 || (nw == top->bw && nh == top->bh)) break;
        DWORD *bits = VirtualAlloc(NULL, (SIZE_T)nw * (SIZE_T)nh * 4, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (bits == NULL) break;
        for (int y = 0; y < nh; y++) {
            for (int x = 0; x < nw; x++) {
                bits[(size_t)y * nw + x] = (x < top->bw && y < top->bh) ? top->bits[(size_t)y * top->bw + x] : 0xffffff;
            }
        }
        VirtualFree(top->bits, 0, MEM_RELEASE);
        top->bits = bits;
        top->bw = nw;
        top->bh = nh;
        refresh_position(top);
        top->rect.right = top->rect.left + nw;
        top->rect.bottom = top->rect.top + nh - top->menu_h;
        struct mui_window info = { top->kid, 0, 0, 0, 0, 0, 0, 0, 0 };
        mone_ui(MUI_INFO, (ULONG_PTR)&info);
        wsend(top, top->ansi, WM_SIZE, info.flags ? SIZE_MAXIMIZED : SIZE_RESTORED, MAKELPARAM(nw, nh - top->menu_h));
        if (W(top->handle) != NULL) InvalidateRect(top->handle, NULL, TRUE);
        break;
    }
    case MUI_EV_FOCUS:
        activate(top);
        break;
    case MUI_EV_BLUR:
        if (active_top == top) {
            active_top = NULL;
            wsend(top, top->ansi, WM_ACTIVATE, WA_INACTIVE, 0);
        }
        break;
    }
}

/* Trae lo que haya del escritorio; espera hasta wait ms si no hay nada. */
static BOOL pump(DWORD wait) {
    BOOL any = FALSE;
    for (;;) {
        struct mui_event e = { 0 };
        e.timeout_ms = any ? 0 : wait;
        if (mone_ui(MUI_GET_EVENT, (ULONG_PTR)&e) != 0) {
            if (any) menus_check_focus(); /* Un clic afuera cierra los menús abiertos. */
            return any;
        }
        translate(&e);
        any = TRUE;
        /* Una tecla a la vez: así GetKeyState dice lo que estaba apretado
         * con esa tecla (Ctrl+S llega como Ctrl+S aunque Ctrl ya se soltó). */
        if (e.type == MUI_EV_KEY || e.type == MUI_EV_KEYUP) return TRUE;
    }
}

static BOOL take(MSG *m, BOOL remove) {
    EnterCriticalSection(&lock);
    while (q_count > 0 && queue[q_head].message == WM_NULL && queue[q_head].hwnd != NULL) {
        q_head = (q_head + 1) % QUEUE_SIZE;
        q_count--;
    }
    BOOL got = q_count > 0;
    if (got) {
        *m = queue[q_head];
        if (remove) { q_head = (q_head + 1) % QUEUE_SIZE; q_count--; }
    }
    LeaveCriticalSection(&lock);
    return got;
}

/* Un mensaje: los de la cola, luego WM_QUIT, WM_PAINT y WM_TIMER. */
static BOOL next_message(MSG *m, BOOL remove) {
    if (take(m, remove)) return TRUE;
    if (quit_posted) {
        ZeroMemory(m, sizeof(*m));
        m->message = WM_QUIT;
        m->wParam = (WPARAM)quit_code;
        if (remove) quit_posted = FALSE;
        return TRUE;
    }
    for (int i = 0; i < MAX_WINDOWS; i++) {
        struct wnd *w = handles[i];
        if (w == NULL || w->parent != NULL) continue;
        struct wnd *inv = find_invalid(w);
        if (inv != NULL) {
            ZeroMemory(m, sizeof(*m));
            m->hwnd = inv->handle;
            m->message = WM_PAINT;
            return TRUE;
        }
    }
    return due_timer(m);
}

BOOL WINAPI PeekMessageW(LPMSG m, HWND h, UINT min_msg, UINT max_msg, UINT flags) {
    (void)h; (void)min_msg; (void)max_msg;
    if (m == NULL) return FALSE;
    if (next_message(m, (flags & PM_REMOVE) != 0)) return TRUE;
    pump(0);
    return next_message(m, (flags & PM_REMOVE) != 0);
}

BOOL WINAPI PeekMessageA(LPMSG m, HWND h, UINT min_msg, UINT max_msg, UINT flags) {
    return PeekMessageW(m, h, min_msg, max_msg, flags);
}

BOOL WINAPI GetMessageW(LPMSG m, HWND h, UINT min_msg, UINT max_msg) {
    (void)h; (void)min_msg; (void)max_msg;
    if (m == NULL) return -1;
    while (!next_message(m, TRUE)) pump(next_timer(100));
    return m->message != WM_QUIT;
}

BOOL WINAPI GetMessageA(LPMSG m, HWND h, UINT min_msg, UINT max_msg) { return GetMessageW(m, h, min_msg, max_msg); }

BOOL WINAPI WaitMessage(void) {
    MSG m;
    while (!next_message(&m, FALSE)) pump(next_timer(100));
    return TRUE;
}

/* Las letras ya llegan como WM_CHAR; aquí solo falta Ctrl + letra, que da
 * el carácter de control (Ctrl+A = 1). Si un atajo (TranslateAccelerator)
 * usó la tecla, el programa no llama a esto y no hay carácter. */
BOOL WINAPI TranslateMessage(const MSG *m) {
    if (m == NULL || m->message != WM_KEYDOWN) return FALSE;
    if (!(keystate[VK_CONTROL] & 0x80) || (keystate[VK_MENU] & 0x80)) return FALSE;
    if (m->wParam < 'A' || m->wParam > 'Z') return FALSE;
    return post(m->hwnd, WM_CHAR, m->wParam - 'A' + 1, 1);
}

static LRESULT dispatch(const MSG *m, BOOL ansi) {
    if (m == NULL) return 0;
    if (m->message == WM_TIMER && m->lParam != 0) {
        ((TIMERPROC)m->lParam)(m->hwnd, WM_TIMER, m->wParam, GetTickCount());
        return 0;
    }
    struct wnd *w = W(m->hwnd);
    if (w == NULL) return 0;
    if (m->message == WM_PAINT) {
        LRESULT r = wsend(w, ansi, WM_PAINT, 0, 0);
        if (W(m->hwnd) != NULL) w->invalid = FALSE;
        return r;
    }
    return wsend(w, ansi, m->message, m->wParam, m->lParam);
}

LRESULT WINAPI DispatchMessageW(const MSG *m) { return dispatch(m, FALSE); }
LRESULT WINAPI DispatchMessageA(const MSG *m) { return dispatch(m, TRUE); }
BOOL WINAPI GetCursorPos(LPPOINT p) { if (p == NULL) return FALSE; *p = cursor; return TRUE; }
SHORT WINAPI GetKeyState(int vk) {
    if (vk < 0 || vk > 255) return 0;
    if (vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON) return (SHORT)(keystate[vk] & 0x80 ? 0xff80 : 0);
    return (SHORT)((keystate[vk] & 0x80 ? 0xff80 : 0) | (keystate[vk] & 1));
}
SHORT WINAPI GetAsyncKeyState(int vk) { return (SHORT)(GetKeyState(vk) & 0x8000); }
BOOL WINAPI GetKeyboardState(PBYTE out) {
    if (out == NULL) return FALSE;
    for (int i = 0; i < 256; i++) out[i] = keystate[i];
    return TRUE;
}
BOOL WINAPI MessageBeep(UINT type) { (void)type; return TRUE; }
DWORD WINAPI GetMessagePos(void) { return MAKELONG(cursor.x, cursor.y); }
LONG WINAPI GetMessageTime(void) { return (LONG)GetTickCount(); }

/* ---- Cuadro de mensaje ---- */

struct msgbox { int result; UINT type; };

static LRESULT CALLBACK msgbox_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    struct msgbox *mb = (struct msgbox *)GetWindowLongPtrW(h, GWLP_USERDATA);
    switch (msg) {
    case WM_CREATE:
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW *)lp)->lpCreateParams);
        return 0;
    case WM_COMMAND:
        if (mb != NULL && HIWORD(wp) == BN_CLICKED) { mb->result = LOWORD(wp); DestroyWindow(h); }
        return 0;
    case WM_CLOSE:
        if (mb != NULL) mb->result = (mb->type & 0xf) == MB_OK ? IDOK : IDCANCEL;
        DestroyWindow(h);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT r;
        GetClientRect(h, &r);
        r.left += 20; r.top += 20; r.right -= 20; r.bottom -= 60;
        SetBkMode(dc, TRANSPARENT);
        WCHAR *t = (WCHAR *)GetPropW(h, L"MONE.texto");
        DrawTextW(dc, t, -1, &r, DT_LEFT | DT_WORDBREAK);
        EndPaint(h, &ps);
        return 0;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* Propiedades (SetProp/GetProp): pocas, en una lista simple. */
static struct { HWND h; WCHAR name[32]; HANDLE v; } props[64];

BOOL WINAPI SetPropW(HWND h, LPCWSTR name, HANDLE v) {
    if (W(h) == NULL || name == NULL || IS_INTRESOURCE(name)) return FALSE;
    int free_slot = -1;
    for (int i = 0; i < 64; i++) {
        if (props[i].h == h && same_name(props[i].name, name)) { props[i].v = v; return TRUE; }
        if (props[i].h == NULL && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) return FALSE;
    props[free_slot].h = h;
    lstrcpynW(props[free_slot].name, name, 32);
    props[free_slot].v = v;
    return TRUE;
}

HANDLE WINAPI GetPropW(HWND h, LPCWSTR name) {
    if (name == NULL || IS_INTRESOURCE(name)) return NULL;
    for (int i = 0; i < 64; i++) if (props[i].h == h && W(h) != NULL && same_name(props[i].name, name)) return props[i].v;
    return NULL;
}

HANDLE WINAPI RemovePropW(HWND h, LPCWSTR name) {
    if (name == NULL || IS_INTRESOURCE(name)) return NULL;
    for (int i = 0; i < 64; i++) {
        if (props[i].h == h && same_name(props[i].name, name)) { props[i].h = NULL; return props[i].v; }
    }
    return NULL;
}

int WINAPI MessageBoxW(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type) {
    static BOOL registered;
    if (!registered) {
        WNDCLASSEXW wc = { sizeof(wc), 0, msgbox_proc, 0, 0, NULL, NULL, NULL, GetSysColorBrush(COLOR_WINDOW), NULL,
                           L"MONE.CuadroDeMensaje", NULL };
        registered = RegisterClassExW(&wc) != 0;
    }
    if (text == NULL) text = L"";
    if (caption == NULL) caption = L"Error";
    struct msgbox mb = { 0, type };
    /* Tamaño según el texto: entre 200 y 480 puntos de ancho, partiendo las líneas largas. */
    int tw = max(MoneTextWidth(NULL, text, -1), 200);
    RECT calc = { 0, 0, min(tw, 480), 0 };
    DrawTextW(NULL, text, -1, &calc, DT_CALCRECT | DT_WORDBREAK | DT_LEFT);
    int cw = max(calc.right, 200) + 40, ch = min(calc.bottom, 20 * 16) + 100;
    HWND h = registered ? CreateWindowExW(0, L"MONE.CuadroDeMensaje", caption, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                                          CW_USEDEFAULT, 0, cw + 2 * FRAME_X, ch + FRAME_TOP + FRAME_BOTTOM,
                                          owner, NULL, NULL, &mb) : NULL;
    if (h == NULL) return mone_msgbox_console(text, caption);
    WCHAR *copy = dup_w(text);
    SetPropW(h, L"MONE.texto", copy);
    static const struct { UINT kind; int ids[3]; LPCWSTR names[3]; } sets[] = {
        { MB_OK, { IDOK, 0, 0 }, { L"Aceptar", NULL, NULL } },
        { MB_OKCANCEL, { IDOK, IDCANCEL, 0 }, { L"Aceptar", L"Cancelar", NULL } },
        { MB_YESNO, { IDYES, IDNO, 0 }, { L"S\u00ed", L"No", NULL } },
        { MB_YESNOCANCEL, { IDYES, IDNO, IDCANCEL }, { L"S\u00ed", L"No", L"Cancelar" } },
        { MB_RETRYCANCEL, { IDRETRY, IDCANCEL, 0 }, { L"Reintentar", L"Cancelar", NULL } },
    };
    int set = 0;
    for (int i = 0; i < 5; i++) if (sets[i].kind == (type & 0xf)) set = i;
    int count = 0;
    while (count < 3 && sets[set].names[count] != NULL) count++;
    for (int i = 0; i < count; i++) {
        int bx = cw - 20 - (count - i) * 100 + 10;
        CreateWindowExW(0, L"Button", sets[set].names[i], WS_CHILD | WS_VISIBLE | (i == 0 ? BS_DEFPUSHBUTTON : 0),
                        bx, ch - 44, 90, 28, h, (HMENU)(ULONG_PTR)sets[set].ids[i], NULL, NULL);
    }
    ShowWindow(h, SW_SHOW);
    if (owner != NULL) EnableWindow(owner, FALSE);
    MSG m;
    while (IsWindow(h)) {
        if (!GetMessageW(&m, NULL, 0, 0)) { PostQuitMessage((int)m.wParam); break; }
        /* Mientras está abierto, solo él recibe el mouse y el teclado. */
        struct wnd *t = W(m.hwnd);
        if (t != NULL && top_of(t) != W(h) && m.message >= WM_KEYFIRST && m.message <= WM_MOUSELAST) continue;
        if (m.message == WM_KEYDOWN && (m.wParam == VK_RETURN || m.wParam == VK_ESCAPE)) {
            mb.result = m.wParam == VK_RETURN ? sets[set].ids[0] : (count > 1 ? IDCANCEL : IDOK);
            DestroyWindow(h);
            break;
        }
        DispatchMessageW(&m);
    }
    if (owner != NULL) { EnableWindow(owner, TRUE); SetForegroundWindow(owner); }
    release(copy);
    return mb.result != 0 ? mb.result : IDOK;
}

int WINAPI MessageBoxA(HWND owner, LPCSTR text, LPCSTR caption, UINT type) {
    WCHAR *t = a_to_w(text), *c = a_to_w(caption);
    int r = MessageBoxW(owner, t, c, type);
    release(t);
    release(c);
    return r;
}

int WINAPI MessageBoxExW(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type, WORD lang) {
    (void)lang;
    return MessageBoxW(owner, text, caption, type);
}

/* ---- Rectángulos ---- */

BOOL WINAPI SetRect(LPRECT r, int l, int t, int rr, int b) {
    if (r == NULL) return FALSE;
    r->left = l; r->top = t; r->right = rr; r->bottom = b;
    return TRUE;
}

BOOL WINAPI SetRectEmpty(LPRECT r) { return SetRect(r, 0, 0, 0, 0); }
BOOL WINAPI CopyRect(LPRECT d, const RECT *s) { if (d == NULL || s == NULL) return FALSE; *d = *s; return TRUE; }
BOOL WINAPI IsRectEmpty(const RECT *r) { return r == NULL || r->left >= r->right || r->top >= r->bottom; }

BOOL WINAPI EqualRect(const RECT *a, const RECT *b) {
    return a != NULL && b != NULL && a->left == b->left && a->top == b->top && a->right == b->right && a->bottom == b->bottom;
}

BOOL WINAPI OffsetRect(LPRECT r, int dx, int dy) {
    if (r == NULL) return FALSE;
    r->left += dx; r->right += dx; r->top += dy; r->bottom += dy;
    return TRUE;
}

BOOL WINAPI InflateRect(LPRECT r, int dx, int dy) {
    if (r == NULL) return FALSE;
    r->left -= dx; r->right += dx; r->top -= dy; r->bottom += dy;
    return TRUE;
}

BOOL WINAPI PtInRect(const RECT *r, POINT p) {
    return r != NULL && p.x >= r->left && p.x < r->right && p.y >= r->top && p.y < r->bottom;
}

BOOL WINAPI IntersectRect(LPRECT d, const RECT *a, const RECT *b) {
    if (d == NULL || a == NULL || b == NULL) return FALSE;
    RECT r = { max(a->left, b->left), max(a->top, b->top), min(a->right, b->right), min(a->bottom, b->bottom) };
    if (r.left >= r.right || r.top >= r.bottom) { SetRectEmpty(d); return FALSE; }
    *d = r;
    return TRUE;
}

BOOL WINAPI UnionRect(LPRECT d, const RECT *a, const RECT *b) {
    if (d == NULL || a == NULL || b == NULL) return FALSE;
    if (IsRectEmpty(a)) return IsRectEmpty(b) ? SetRectEmpty(d) && FALSE : CopyRect(d, b);
    if (IsRectEmpty(b)) return CopyRect(d, a);
    return SetRect(d, min(a->left, b->left), min(a->top, b->top), max(a->right, b->right), max(a->bottom, b->bottom));
}

/* Sin biblioteca de C: el compilador las usa para copiar estructuras. */
void *memcpy(void *d, const void *s, size_t n) {
    unsigned char *a = d;
    const unsigned char *b = s;
    while (n--) *a++ = *b++;
    return d;
}

void *memset(void *d, int c, size_t n) {
    unsigned char *a = d;
    while (n--) *a++ = (unsigned char)c;
    return d;
}

void *memmove(void *d, const void *s, size_t n) {
    unsigned char *a = d;
    const unsigned char *b = s;
    if (a < b) {
        while (n--) *a++ = *b++;
    } else {
        while (n--) a[n] = b[n];
    }
    return d;
}
