/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Más funciones de la user32.dll de MONE: atajos de teclado de los
 * recursos (aceleradores), la pantalla (un solo monitor), la posición
 * guardada de las ventanas y los mensajes registrados. */
#define WINUSERAPI
#include <stddef.h>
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
    /* Una hija se cuenta desde el área de adentro de su madre. */
    if (GetWindowLongW(h, GWL_STYLE) & WS_CHILD) MapWindowPoints(NULL, GetParent(h), (POINT *)&r, 2);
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

/* ---- Ajustes del sistema (SystemParametersInfo) ---- */

static void default_logfont(LOGFONTW *lf, BOOL bold) {
    ZeroMemory(lf, sizeof(*lf));
    lf->lfHeight = -12;
    lf->lfWeight = bold ? FW_BOLD : FW_NORMAL;
    lf->lfCharSet = DEFAULT_CHARSET;
    lf->lfQuality = DEFAULT_QUALITY;
    lstrcpyW(lf->lfFaceName, L"MONE Letra");
}

BOOL WINAPI SystemParametersInfoW(UINT action, UINT uparam, PVOID p, UINT winini) {
    (void)winini;
    switch (action) {
    case SPI_GETWORKAREA: {
        if (p == NULL) return FALSE;
        MONITORINFO mi;
        ZeroMemory(&mi, sizeof(mi));
        mi.cbSize = sizeof(mi);
        if (!GetMonitorInfoW(MonitorFromPoint((POINT){ 0, 0 }, 0), &mi)) return FALSE;
        *(RECT *)p = mi.rcWork;
        return TRUE;
    }
    case SPI_GETNONCLIENTMETRICS: {
        NONCLIENTMETRICSW *m = p;
        if (m == NULL || m->cbSize < offsetof(NONCLIENTMETRICSW, lfMessageFont) + sizeof(LOGFONTW)) return FALSE;
        UINT size = m->cbSize;
        ZeroMemory(m, size);
        m->cbSize = size;
        m->iBorderWidth = 1;
        m->iScrollWidth = m->iScrollHeight = GetSystemMetrics(SM_CXVSCROLL);
        m->iCaptionWidth = m->iCaptionHeight = GetSystemMetrics(SM_CYCAPTION);
        m->iSmCaptionWidth = m->iSmCaptionHeight = GetSystemMetrics(SM_CYCAPTION);
        m->iMenuWidth = m->iMenuHeight = MENU_BAR_H;
        default_logfont(&m->lfCaptionFont, TRUE);
        default_logfont(&m->lfSmCaptionFont, TRUE);
        default_logfont(&m->lfMenuFont, FALSE);
        default_logfont(&m->lfStatusFont, FALSE);
        default_logfont(&m->lfMessageFont, FALSE);
        return TRUE;
    }
    case SPI_GETICONTITLELOGFONT:
        if (p == NULL) return FALSE;
        default_logfont(p, FALSE);
        return TRUE;
    case SPI_GETWHEELSCROLLLINES:
        if (p == NULL) return FALSE;
        *(UINT *)p = 3;
        return TRUE;
    case SPI_GETKEYBOARDCUES: case SPI_GETFLATMENU: case SPI_GETDROPSHADOW: case SPI_GETHOTTRACKING:
    case SPI_GETLISTBOXSMOOTHSCROLLING: case SPI_GETGRADIENTCAPTIONS: case SPI_GETMENUANIMATION:
    case SPI_GETCOMBOBOXANIMATION: case SPI_GETTOOLTIPANIMATION: case SPI_GETSCREENREADER:
        if (p == NULL) return FALSE;
        *(BOOL *)p = FALSE;
        return TRUE;
    case SPI_GETFONTSMOOTHING:
        if (p == NULL) return FALSE;
        *(BOOL *)p = TRUE;
        return TRUE;
    case SPI_GETBEEP:
        if (p == NULL) return FALSE;
        *(BOOL *)p = FALSE;
        return TRUE;
    case SPI_GETDRAGFULLWINDOWS:
        if (p == NULL) return FALSE;
        *(BOOL *)p = TRUE;
        return TRUE;
    case SPI_GETMOUSEHOVERWIDTH: case SPI_GETMOUSEHOVERHEIGHT:
        if (p == NULL) return FALSE;
        *(UINT *)p = 4;
        return TRUE;
    case SPI_GETMOUSEHOVERTIME: case SPI_GETMENUSHOWDELAY:
        if (p == NULL) return FALSE;
        *(UINT *)p = 400;
        return TRUE;
    case SPI_GETFOCUSBORDERWIDTH: case SPI_GETFOCUSBORDERHEIGHT:
        if (p == NULL) return FALSE;
        *(UINT *)p = 1;
        return TRUE;
    case SPI_GETHIGHCONTRAST: {
        HIGHCONTRASTW *hc = p;
        if (hc == NULL) return FALSE;
        hc->dwFlags = 0;
        hc->lpszDefaultScheme = NULL;
        return TRUE;
    }
    case SPI_SETWORKAREA: case SPI_SETDESKWALLPAPER:
        (void)uparam;
        return FALSE;
    default:
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
}

BOOL WINAPI SystemParametersInfoA(UINT action, UINT uparam, PVOID p, UINT winini) {
    if (action == SPI_GETNONCLIENTMETRICS || action == SPI_GETICONTITLELOGFONT) {
        /* Las letras van en LOGFONTA: se piden en W y se pasan. */
        if (p == NULL) return FALSE;
        if (action == SPI_GETICONTITLELOGFONT) {
            LOGFONTW w;
            if (!SystemParametersInfoW(action, uparam, &w, winini)) return FALSE;
            LOGFONTA *a = p;
            CopyMemory(a, &w, offsetof(LOGFONTA, lfFaceName));
            WideCharToMultiByte(CP_ACP, 0, w.lfFaceName, -1, a->lfFaceName, LF_FACESIZE, NULL, NULL);
            return TRUE;
        }
        NONCLIENTMETRICSA *a = p;
        NONCLIENTMETRICSW w;
        ZeroMemory(&w, sizeof(w));
        w.cbSize = sizeof(w);
        if (!SystemParametersInfoW(action, uparam, &w, winini)) return FALSE;
        UINT size = a->cbSize;
        ZeroMemory(a, size);
        a->cbSize = size;
        a->iBorderWidth = w.iBorderWidth;
        a->iScrollWidth = w.iScrollWidth; a->iScrollHeight = w.iScrollHeight;
        a->iCaptionWidth = w.iCaptionWidth; a->iCaptionHeight = w.iCaptionHeight;
        a->iSmCaptionWidth = w.iSmCaptionWidth; a->iSmCaptionHeight = w.iSmCaptionHeight;
        a->iMenuWidth = w.iMenuWidth; a->iMenuHeight = w.iMenuHeight;
        LOGFONTA *dst[] = { &a->lfCaptionFont, &a->lfSmCaptionFont, &a->lfMenuFont, &a->lfStatusFont, &a->lfMessageFont };
        LOGFONTW *src[] = { &w.lfCaptionFont, &w.lfSmCaptionFont, &w.lfMenuFont, &w.lfStatusFont, &w.lfMessageFont };
        for (int i = 0; i < 5; i++) {
            CopyMemory(dst[i], src[i], offsetof(LOGFONTA, lfFaceName));
            WideCharToMultiByte(CP_ACP, 0, src[i]->lfFaceName, -1, dst[i]->lfFaceName, LF_FACESIZE, NULL, NULL);
        }
        return TRUE;
    }
    return SystemParametersInfoW(action, uparam, p, winini);
}

/* ---- Teclas: código virtual <-> código de exploración (teclado PC) ---- */

static const BYTE vk_scan[][2] = {
    { VK_ESCAPE, 0x01 }, { '1', 0x02 }, { '2', 0x03 }, { '3', 0x04 }, { '4', 0x05 }, { '5', 0x06 },
    { '6', 0x07 }, { '7', 0x08 }, { '8', 0x09 }, { '9', 0x0a }, { '0', 0x0b }, { VK_BACK, 0x0e },
    { VK_TAB, 0x0f }, { 'Q', 0x10 }, { 'W', 0x11 }, { 'E', 0x12 }, { 'R', 0x13 }, { 'T', 0x14 },
    { 'Y', 0x15 }, { 'U', 0x16 }, { 'I', 0x17 }, { 'O', 0x18 }, { 'P', 0x19 }, { VK_RETURN, 0x1c },
    { VK_CONTROL, 0x1d }, { 'A', 0x1e }, { 'S', 0x1f }, { 'D', 0x20 }, { 'F', 0x21 }, { 'G', 0x22 },
    { 'H', 0x23 }, { 'J', 0x24 }, { 'K', 0x25 }, { 'L', 0x26 }, { VK_SHIFT, 0x2a }, { 'Z', 0x2c },
    { 'X', 0x2d }, { 'C', 0x2e }, { 'V', 0x2f }, { 'B', 0x30 }, { 'N', 0x31 }, { 'M', 0x32 },
    { VK_MULTIPLY, 0x37 }, { VK_MENU, 0x38 }, { VK_SPACE, 0x39 }, { VK_CAPITAL, 0x3a },
    { VK_F1, 0x3b }, { VK_F2, 0x3c }, { VK_F3, 0x3d }, { VK_F4, 0x3e }, { VK_F5, 0x3f }, { VK_F6, 0x40 },
    { VK_F7, 0x41 }, { VK_F8, 0x42 }, { VK_F9, 0x43 }, { VK_F10, 0x44 }, { VK_F11, 0x57 }, { VK_F12, 0x58 },
    { VK_HOME, 0x47 }, { VK_UP, 0x48 }, { VK_PRIOR, 0x49 }, { VK_LEFT, 0x4b }, { VK_RIGHT, 0x4d },
    { VK_END, 0x4f }, { VK_DOWN, 0x50 }, { VK_NEXT, 0x51 }, { VK_INSERT, 0x52 }, { VK_DELETE, 0x53 },
};

UINT WINAPI MapVirtualKeyW(UINT code, UINT type) {
    int n = (int)(sizeof(vk_scan) / sizeof(vk_scan[0]));
    switch (type) {
    case MAPVK_VK_TO_VSC: case MAPVK_VK_TO_VSC_EX:
        for (int i = 0; i < n; i++) if (vk_scan[i][0] == code) return vk_scan[i][1];
        return 0;
    case MAPVK_VSC_TO_VK: case MAPVK_VSC_TO_VK_EX:
        for (int i = 0; i < n; i++) if (vk_scan[i][1] == code) return vk_scan[i][0];
        return 0;
    case MAPVK_VK_TO_CHAR:
        if ((code >= '0' && code <= '9') || (code >= 'A' && code <= 'Z')) return code;
        if (code == VK_SPACE) return ' ';
        return 0;
    default:
        return 0;
    }
}

UINT WINAPI MapVirtualKeyA(UINT code, UINT type) { return MapVirtualKeyW(code, type); }
