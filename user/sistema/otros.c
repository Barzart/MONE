/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Más funciones de la user32.dll de MONE: atajos de teclado de los
 * recursos (aceleradores), la pantalla (un solo monitor), la posición
 * guardada de las ventanas y los mensajes registrados. */
#define WINUSERAPI
#include <windows.h>
#include "user32_int.h"

/* ---- Atajos de teclado ---- */

#define ACCEL_MAGIC 0x4c454341u /* "ACEL" */
#define MAX_ACCEL   1024

struct acceltable {
    DWORD magic;
    int n;
    ACCEL keys[];
};

static struct acceltable *table(HACCEL h) {
    struct acceltable *t = (struct acceltable *)h;
    if (t == NULL) return NULL;
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(t, &mbi, sizeof(mbi)) == 0 || mbi.State != MEM_COMMIT) return NULL;
    return t->magic == ACCEL_MAGIC ? t : NULL;
}

HACCEL WINAPI CreateAcceleratorTableW(LPACCEL keys, int n) {
    if (keys == NULL || n <= 0 || n > MAX_ACCEL) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    struct acceltable *t = alloc(sizeof(*t) + (size_t)n * sizeof(ACCEL));
    if (t == NULL) return NULL;
    t->magic = ACCEL_MAGIC;
    t->n = n;
    CopyMemory(t->keys, keys, (size_t)n * sizeof(ACCEL));
    return (HACCEL)t;
}

HACCEL WINAPI CreateAcceleratorTableA(LPACCEL keys, int n) { return CreateAcceleratorTableW(keys, n); }

BOOL WINAPI DestroyAcceleratorTable(HACCEL h) {
    struct acceltable *t = table(h);
    if (t == NULL) return FALSE;
    t->magic = 0;
    release(t);
    return TRUE;
}

int WINAPI CopyAcceleratorTableW(HACCEL h, LPACCEL out, int n) {
    struct acceltable *t = table(h);
    if (t == NULL) return 0;
    if (out == NULL) return t->n;
    int k = min(n, t->n);
    CopyMemory(out, t->keys, (size_t)max(k, 0) * sizeof(ACCEL));
    return k;
}

/* En los recursos: entradas de 8 bytes (banderas, tecla, orden, relleno);
 * la última tiene el bit 0x80. */
HACCEL WINAPI LoadAcceleratorsW(HINSTANCE inst, LPCWSTR name) {
    if (inst == NULL) inst = GetModuleHandleW(NULL);
    HRSRC res = FindResourceW(inst, name, (LPCWSTR)RT_ACCELERATOR);
    if (res == NULL) return NULL;
    DWORD size = SizeofResource(inst, res);
    const WORD *p = LockResource(LoadResource(inst, res));
    if (p == NULL) return NULL;
    int n = (int)min(size / 8, (DWORD)MAX_ACCEL);
    if (n == 0) return NULL;
    ACCEL *keys = alloc((size_t)n * sizeof(ACCEL));
    if (keys == NULL) return NULL;
    int k = 0;
    for (int i = 0; i < n; i++) {
        keys[k].fVirt = (BYTE)(p[i * 4] & 0x7f);
        keys[k].key = p[i * 4 + 1];
        keys[k].cmd = p[i * 4 + 2];
        k++;
        if (p[i * 4] & 0x80) break;
    }
    HACCEL h = k > 0 ? CreateAcceleratorTableW(keys, k) : NULL;
    release(keys);
    return h;
}

HACCEL WINAPI LoadAcceleratorsA(HINSTANCE inst, LPCSTR name) {
    if (IS_INTRESOURCE(name)) return LoadAcceleratorsW(inst, (LPCWSTR)name);
    WCHAR *n = a_to_w(name);
    HACCEL h = LoadAcceleratorsW(inst, n);
    release(n);
    return h;
}

int WINAPI TranslateAcceleratorW(HWND h, HACCEL a, LPMSG m) {
    struct acceltable *t = table(a);
    if (t == NULL || m == NULL || h == NULL) return 0;
    BOOL key = m->message == WM_KEYDOWN || m->message == WM_SYSKEYDOWN;
    BOOL chr = m->message == WM_CHAR || m->message == WM_SYSCHAR;
    if (!key && !chr) return 0;
    BYTE mods = (GetKeyState(VK_SHIFT) < 0 ? FSHIFT : 0) | (GetKeyState(VK_CONTROL) < 0 ? FCONTROL : 0)
              | (GetKeyState(VK_MENU) < 0 ? FALT : 0);
    for (int i = 0; i < t->n; i++) {
        ACCEL *k = &t->keys[i];
        BOOL hit;
        if (k->fVirt & FVIRTKEY) hit = key && k->key == (WORD)m->wParam && (k->fVirt & (FSHIFT | FCONTROL | FALT)) == mods;
        else hit = chr && k->key == (WORD)m->wParam && ((k->fVirt & FALT) != 0) == ((mods & FALT) != 0);
        if (!hit) continue;
        SendMessageW(h, WM_COMMAND, MAKEWPARAM(k->cmd, 1), 0);
        return 1;
    }
    return 0;
}

int WINAPI TranslateAcceleratorA(HWND h, HACCEL a, LPMSG m) { return TranslateAcceleratorW(h, a, m); }

/* ---- La pantalla: por ahora un solo monitor ---- */

#define MONITOR ((HMONITOR)(ULONG_PTR)0x10020)

HMONITOR WINAPI MonitorFromRect(LPCRECT r, DWORD flags) { (void)r; (void)flags; return MONITOR; }
HMONITOR WINAPI MonitorFromPoint(POINT p, DWORD flags) { (void)p; (void)flags; return MONITOR; }
HMONITOR WINAPI MonitorFromWindow(HWND h, DWORD flags) { (void)h; (void)flags; return MONITOR; }

static BOOL monitor_info(HMONITOR m, LPMONITORINFO info, BOOL wide) {
    if (m != MONITOR || info == NULL) return FALSE;
    DWORD size = info->cbSize;
    if (size != sizeof(MONITORINFO) && size != sizeof(MONITORINFOEXW) && size != sizeof(MONITORINFOEXA)) return FALSE;
    struct mui_window s = { 0 };
    RECT work = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    if (mone_ui(MUI_INFO, (ULONG_PTR)&s) == 0) SetRect(&work, s.x, s.y, s.x + (int)s.w, s.y + (int)s.h);
    SetRect(&info->rcMonitor, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    info->rcWork = work;
    info->dwFlags = MONITORINFOF_PRIMARY;
    if (wide && size == sizeof(MONITORINFOEXW)) lstrcpyW(((MONITORINFOEXW *)info)->szDevice, L"\\\\.\\DISPLAY1");
    if (!wide && size == sizeof(MONITORINFOEXA)) lstrcpyA(((MONITORINFOEXA *)info)->szDevice, "\\\\.\\DISPLAY1");
    return TRUE;
}

BOOL WINAPI GetMonitorInfoW(HMONITOR m, LPMONITORINFO info) { return monitor_info(m, info, TRUE); }
BOOL WINAPI GetMonitorInfoA(HMONITOR m, LPMONITORINFO info) { return monitor_info(m, info, FALSE); }

BOOL WINAPI EnumDisplayMonitors(HDC dc, LPCRECT clip, MONITORENUMPROC proc, LPARAM lp) {
    (void)dc; (void)clip;
    if (proc == NULL) return FALSE;
    RECT r = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    proc(MONITOR, NULL, &r, lp);
    return TRUE;
}

UINT WINAPI GetDpiForWindow(HWND h) { (void)h; return 96; }
UINT WINAPI GetDpiForSystem(void) { return 96; }
BOOL WINAPI SetProcessDPIAware(void) { return TRUE; }
BOOL WINAPI IsProcessDPIAware(void) { return TRUE; }

/* ---- Posición guardada de las ventanas ---- */

BOOL WINAPI GetWindowPlacement(HWND h, WINDOWPLACEMENT *wp) {
    struct wnd *w = W(h);
    if (w == NULL || wp == NULL) return FALSE;
    RECT r;
    GetWindowRect(h, &r);
    wp->length = sizeof(*wp);
    wp->flags = 0;
    wp->showCmd = IsWindowVisible(h) ? SW_SHOWNORMAL : SW_HIDE;
    wp->ptMinPosition.x = wp->ptMinPosition.y = -1;
    wp->ptMaxPosition.x = wp->ptMaxPosition.y = -1;
    wp->rcNormalPosition = r;
    return TRUE;
}

BOOL WINAPI SetWindowPlacement(HWND h, const WINDOWPLACEMENT *wp) {
    if (wp == NULL || W(h) == NULL) return FALSE;
    const RECT *r = &wp->rcNormalPosition;
    MoveWindow(h, r->left, r->top, r->right - r->left, r->bottom - r->top, TRUE);
    if (wp->showCmd != SW_HIDE) ShowWindow(h, wp->showCmd);
    return TRUE;
}

/* ---- Mensajes registrados: un número fijo por nombre ---- */

#define MAX_REGISTERED 256
static WCHAR *registered[MAX_REGISTERED];
static int registered_n;

UINT WINAPI RegisterWindowMessageW(LPCWSTR name) {
    if (name == NULL || name[0] == 0) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    for (int i = 0; i < registered_n; i++) {
        if (CompareStringW(LOCALE_INVARIANT, NORM_IGNORECASE, registered[i], -1, name, -1) == CSTR_EQUAL) return 0xc000 + i;
    }
    if (registered_n >= MAX_REGISTERED) return 0;
    registered[registered_n] = dup_w(name);
    if (registered[registered_n] == NULL) return 0;
    return 0xc000 + registered_n++;
}

UINT WINAPI RegisterWindowMessageA(LPCSTR name) {
    WCHAR *n = a_to_w(name);
    UINT r = n != NULL ? RegisterWindowMessageW(n) : 0;
    release(n);
    return r;
}

/* ---- Ayuda: todavía no hay ---- */

BOOL WINAPI WinHelpW(HWND h, LPCWSTR file, UINT cmd, ULONG_PTR data) {
    (void)h; (void)file; (void)cmd; (void)data;
    return FALSE;
}

BOOL WINAPI WinHelpA(HWND h, LPCSTR file, UINT cmd, ULONG_PTR data) {
    (void)h; (void)file; (void)cmd; (void)data;
    return FALSE;
}

/* ---- Doble clic ---- */

static UINT double_click_ms = 500;

UINT WINAPI GetDoubleClickTime(void) { return double_click_ms; }

BOOL WINAPI SetDoubleClickTime(UINT ms) {
    double_click_ms = ms == 0 ? 500 : ms > 5000 ? 5000 : ms;
    return TRUE;
}
