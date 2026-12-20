/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Portapapeles de la user32.dll de MONE. El texto lo guarda el kernel
 * (MUI_CLIP_SET / MUI_CLIP_GET), así que se puede copiar de un programa y
 * pegar en otro. Por ahora solo texto: CF_UNICODETEXT, y CF_TEXT y
 * CF_OEMTEXT convertidos desde él. */
#define WINUSERAPI
#include <windows.h>
#include "user32_int.h"

static HWND open_by;
static BOOL is_open;
static HGLOBAL last_get;   /* Lo que devolvió GetClipboardData; vale hasta cerrar o vaciar. */
static int last_get_format;

static void forget(void) {
    if (last_get != NULL) GlobalFree(last_get);
    last_get = NULL;
    last_get_format = 0;
}

BOOL WINAPI OpenClipboard(HWND h) {
    if (is_open) { SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
    is_open = TRUE;
    open_by = h;
    return TRUE;
}

BOOL WINAPI CloseClipboard(void) {
    if (!is_open) return FALSE;
    is_open = FALSE;
    open_by = NULL;
    return TRUE;
}

HWND WINAPI GetOpenClipboardWindow(void) { return is_open ? open_by : NULL; }
HWND WINAPI GetClipboardOwner(void) { return NULL; }

BOOL WINAPI EmptyClipboard(void) {
    if (!is_open) return FALSE;
    forget();
    struct mui_clip c = { 0, 0, 0 };
    return mone_ui(MUI_CLIP_SET, (ULONG_PTR)&c) >= 0;
}

static ULONG clip_bytes(ULONG *seq) {
    struct mui_clip c = { 0, 0, 0 };
    if (mone_ui(MUI_CLIP_GET, (ULONG_PTR)&c) < 0) return 0;
    if (seq != NULL) *seq = c.seq;
    return c.bytes;
}

DWORD WINAPI GetClipboardSequenceNumber(void) {
    ULONG seq = 0;
    clip_bytes(&seq);
    return seq;
}

static BOOL text_format(UINT f) { return f == CF_UNICODETEXT || f == CF_TEXT || f == CF_OEMTEXT; }

BOOL WINAPI IsClipboardFormatAvailable(UINT f) { return text_format(f) && clip_bytes(NULL) > 0; }
int WINAPI CountClipboardFormats(void) { return clip_bytes(NULL) > 0 ? 3 : 0; }

UINT WINAPI EnumClipboardFormats(UINT f) {
    if (clip_bytes(NULL) == 0) return 0;
    switch (f) {
    case 0: return CF_UNICODETEXT;
    case CF_UNICODETEXT: return CF_TEXT;
    case CF_TEXT: return CF_OEMTEXT;
    default: return 0;
    }
}

int WINAPI GetPriorityClipboardFormat(UINT *list, int n) {
    if (clip_bytes(NULL) == 0) return 0;
    for (int i = 0; list != NULL && i < n; i++) if (text_format(list[i])) return (int)list[i];
    return -1;
}

HANDLE WINAPI SetClipboardData(UINT f, HANDLE data) {
    if (!is_open || data == NULL || !text_format(f)) { SetLastError(ERROR_CLIPBOARD_NOT_OPEN); return NULL; }
    SIZE_T size = GlobalSize(data);
    const void *p = GlobalLock(data);
    if (p == NULL) return NULL;
    WCHAR *text = NULL;
    int n = 0;
    if (f == CF_UNICODETEXT) {
        const WCHAR *w = p;
        SIZE_T max = size / sizeof(WCHAR);
        while ((SIZE_T)n < max && w[n] != 0) n++;
        text = alloc(((SIZE_T)n + 1) * sizeof(WCHAR));
        if (text != NULL) CopyMemory(text, w, (SIZE_T)n * sizeof(WCHAR));
    } else {
        const char *a = p;
        int len = 0;
        while ((SIZE_T)len < size && a[len] != 0) len++;
        n = MultiByteToWideChar(f == CF_OEMTEXT ? CP_OEMCP : CP_ACP, 0, a, len, NULL, 0);
        text = alloc(((SIZE_T)n + 1) * sizeof(WCHAR));
        if (text != NULL) MultiByteToWideChar(f == CF_OEMTEXT ? CP_OEMCP : CP_ACP, 0, a, len, text, n);
    }
    GlobalUnlock(data);
    if (text == NULL) return NULL;
    if ((ULONG)n * sizeof(WCHAR) > MUI_CLIP_MAX) n = MUI_CLIP_MAX / sizeof(WCHAR);
    struct mui_clip c = { (ULONG_PTR)text, (ULONG)n * sizeof(WCHAR), 0 };
    LONG st = mone_ui(MUI_CLIP_SET, (ULONG_PTR)&c);
    release(text);
    if (st < 0) return NULL;
    /* El programa ya no es dueño de los datos: el sistema los libera. */
    GlobalFree(data);
    forget();
    return data;
}

HANDLE WINAPI GetClipboardData(UINT f) {
    if (!is_open || !text_format(f)) return NULL;
    if (last_get != NULL && last_get_format == (int)f) return last_get;
    WCHAR *text = NULL;
    ULONG bytes = 0;
    for (int tries = 0; tries < 4; tries++) { /* Otro programa puede cambiarlo entre medio. */
        bytes = clip_bytes(NULL);
        if (bytes == 0) return NULL;
        release(text);
        text = alloc(bytes + sizeof(WCHAR));
        if (text == NULL) return NULL;
        struct mui_clip c = { (ULONG_PTR)text, bytes, 0 };
        LONG st = mone_ui(MUI_CLIP_GET, (ULONG_PTR)&c);
        if (st >= 0) { bytes = c.bytes; break; }
        bytes = 0;
    }
    if (bytes == 0) { release(text); return NULL; }
    int n = (int)(bytes / sizeof(WCHAR));
    text[n] = 0;
    HGLOBAL g;
    if (f == CF_UNICODETEXT) {
        g = GlobalAlloc(GMEM_MOVEABLE, ((SIZE_T)n + 1) * sizeof(WCHAR));
        WCHAR *d = g ? GlobalLock(g) : NULL;
        if (d != NULL) { CopyMemory(d, text, ((SIZE_T)n + 1) * sizeof(WCHAR)); GlobalUnlock(g); }
    } else {
        UINT cp = f == CF_OEMTEXT ? CP_OEMCP : CP_ACP;
        int len = WideCharToMultiByte(cp, 0, text, n + 1, NULL, 0, NULL, NULL);
        g = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)max(len, 1));
        char *d = g ? GlobalLock(g) : NULL;
        if (d != NULL) { WideCharToMultiByte(cp, 0, text, n + 1, d, len, NULL, NULL); GlobalUnlock(g); }
    }
    release(text);
    forget();
    last_get = g;
    last_get_format = (int)f;
    return g;
}

UINT WINAPI RegisterClipboardFormatW(LPCWSTR name) { (void)name; return 0xc100; }
UINT WINAPI RegisterClipboardFormatA(LPCSTR name) { (void)name; return 0xc100; }

int WINAPI GetClipboardFormatNameW(UINT f, LPWSTR out, int n) { (void)f; if (out && n > 0) out[0] = 0; return 0; }

/* Texto para el portapapeles desde las casillas de texto. */
BOOL clipboard_set_text(HWND owner, LPCWSTR s, int n) {
    if (!OpenClipboard(owner)) return FALSE;
    EmptyClipboard();
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, ((SIZE_T)n + 1) * sizeof(WCHAR));
    WCHAR *d = g ? GlobalLock(g) : NULL;
    BOOL ok = FALSE;
    if (d != NULL) {
        CopyMemory(d, s, (SIZE_T)n * sizeof(WCHAR));
        d[n] = 0;
        GlobalUnlock(g);
        ok = SetClipboardData(CF_UNICODETEXT, g) != NULL;
        if (!ok) GlobalFree(g);
    }
    CloseClipboard();
    return ok;
}

WCHAR *clipboard_get_text(HWND owner) {
    if (!OpenClipboard(owner)) return NULL;
    WCHAR *out = NULL;
    HANDLE g = GetClipboardData(CF_UNICODETEXT);
    const WCHAR *s = g ? GlobalLock(g) : NULL;
    if (s != NULL) {
        out = dup_w(s);
        GlobalUnlock(g);
    }
    CloseClipboard();
    return out;
}
