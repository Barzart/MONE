/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* shlwapi.dll de MONE: funciones de texto (Str*) y de rutas de archivos
 * (Path*) que usan muchos programas de Windows, como el Bloc de notas. */
#define _SHLWAPI_
#include <windows.h>
#include <shlwapi.h>
#include "minic.h"

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst; (void)reason; (void)reserved;
    return TRUE;
}

static int len_w(LPCWSTR s) { int n = 0; while (s[n]) n++; return n; }
static int len_a(LPCSTR s) { int n = 0; while (s[n]) n++; return n; }

static WCHAR up_w(WCHAR c) {
    WCHAR s[2] = { c, 0 };
    CharUpperBuffW(s, 1);
    return s[0];
}

static int cmp_n(LPCWSTR a, LPCWSTR b, int n, BOOL nocase) {
    if (a == NULL || b == NULL) return a == b ? 0 : a == NULL ? -1 : 1;
    for (int i = 0; i < n; i++) {
        WCHAR x = nocase ? up_w(a[i]) : a[i], y = nocase ? up_w(b[i]) : b[i];
        if (x != y) return x < y ? -1 : 1;
        if (x == 0) return 0;
    }
    return 0;
}

/* ---- Comparar y buscar texto ---- */

int WINAPI StrCmpNW(LPCWSTR a, LPCWSTR b, int n) { return cmp_n(a, b, n, FALSE); }
int WINAPI StrCmpNIW(LPCWSTR a, LPCWSTR b, int n) { return cmp_n(a, b, n, TRUE); }
int WINAPI StrCmpW(LPCWSTR a, LPCWSTR b) { return cmp_n(a, b, 0x7fffffff, FALSE); }
int WINAPI StrCmpIW(LPCWSTR a, LPCWSTR b) { return cmp_n(a, b, 0x7fffffff, TRUE); }
int WINAPI StrCmpNA(LPCSTR a, LPCSTR b, int n) { return CompareStringA(LOCALE_USER_DEFAULT, 0, a, min(n, len_a(a)), b, min(n, len_a(b))) - 2; }
int WINAPI StrCmpNIA(LPCSTR a, LPCSTR b, int n) { return CompareStringA(LOCALE_USER_DEFAULT, NORM_IGNORECASE, a, min(n, len_a(a)), b, min(n, len_a(b))) - 2; }

/* Como el Explorador: los números dentro del nombre se comparan por valor. */
int WINAPI StrCmpLogicalW(LPCWSTR a, LPCWSTR b) {
    if (a == NULL || b == NULL) return a == b ? 0 : a == NULL ? -1 : 1;
    while (*a && *b) {
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {
            unsigned long long x = 0, y = 0;
            while (*a >= '0' && *a <= '9') x = x * 10 + (unsigned)(*a++ - '0');
            while (*b >= '0' && *b <= '9') y = y * 10 + (unsigned)(*b++ - '0');
            if (x != y) return x < y ? -1 : 1;
            continue;
        }
        WCHAR x = up_w(*a), y = up_w(*b);
        if (x != y) return x < y ? -1 : 1;
        a++;
        b++;
    }
    return *a ? 1 : *b ? -1 : 0;
}

static LPWSTR find(LPCWSTR s, LPCWSTR what, BOOL nocase) {
    if (s == NULL || what == NULL) return NULL;
    int n = len_w(what);
    if (n == 0) return NULL;
    for (; *s; s++) if (cmp_n(s, what, n, nocase) == 0) return (LPWSTR)s;
    return NULL;
}

LPWSTR WINAPI StrStrW(LPCWSTR s, LPCWSTR what) { return find(s, what, FALSE); }
LPWSTR WINAPI StrStrIW(LPCWSTR s, LPCWSTR what) { return find(s, what, TRUE); }

LPSTR WINAPI StrStrA(LPCSTR s, LPCSTR what) {
    if (s == NULL || what == NULL || !*what) return NULL;
    int n = len_a(what);
    for (; *s; s++) {
        int i = 0;
        while (i < n && s[i] == what[i]) i++;
        if (i == n) return (LPSTR)s;
    }
    return NULL;
}

LPSTR WINAPI StrStrIA(LPCSTR s, LPCSTR what) {
    if (s == NULL || what == NULL || !*what) return NULL;
    int n = len_a(what);
    for (; *s; s++) if (CompareStringA(LOCALE_USER_DEFAULT, NORM_IGNORECASE, s, min(n, len_a(s)), what, n) == CSTR_EQUAL) return (LPSTR)s;
    return NULL;
}

/* La última vez que aparece what antes de end (o del final). */
LPWSTR WINAPI StrRStrIW(LPCWSTR s, LPCWSTR end, LPCWSTR what) {
    if (s == NULL || what == NULL || !*what) return NULL;
    int n = len_w(what);
    if (end == NULL) end = s + len_w(s);
    for (LPCWSTR p = end - 1; p >= s; p--) {
        if (p + n <= s + len_w(s) && cmp_n(p, what, n, TRUE) == 0) return (LPWSTR)p;
    }
    return NULL;
}

LPWSTR WINAPI StrChrW(LPCWSTR s, WCHAR c) {
    if (s == NULL) return NULL;
    for (; *s; s++) if (*s == c) return (LPWSTR)s;
    return NULL;
}

LPWSTR WINAPI StrChrIW(LPCWSTR s, WCHAR c) {
    if (s == NULL) return NULL;
    WCHAR u = up_w(c);
    for (; *s; s++) if (up_w(*s) == u) return (LPWSTR)s;
    return NULL;
}

LPSTR WINAPI StrChrA(LPCSTR s, WORD c) {
    if (s == NULL) return NULL;
    for (; *s; s++) if ((BYTE)*s == c) return (LPSTR)s;
    return NULL;
}

LPWSTR WINAPI StrRChrW(LPCWSTR s, LPCWSTR end, WCHAR c) {
    if (s == NULL) return NULL;
    LPCWSTR found = NULL;
    for (; *s && (end == NULL || s < end); s++) if (*s == c) found = s;
    return (LPWSTR)found;
}

LPWSTR WINAPI StrPBrkW(LPCWSTR s, LPCWSTR set) {
    if (s == NULL || set == NULL) return NULL;
    for (; *s; s++) if (StrChrW(set, *s)) return (LPWSTR)s;
    return NULL;
}

int WINAPI StrSpnW(LPCWSTR s, LPCWSTR set) {
    int n = 0;
    while (s && s[n] && StrChrW(set, s[n])) n++;
    return n;
}

int WINAPI StrCSpnW(LPCWSTR s, LPCWSTR set) {
    int n = 0;
    while (s && s[n] && !StrChrW(set, s[n])) n++;
    return n;
}

/* ---- Copiar y convertir ---- */

LPWSTR WINAPI StrCpyW(LPWSTR d, LPCWSTR s) { return lstrcpyW(d, s); }
LPWSTR WINAPI StrCatW(LPWSTR d, LPCWSTR s) { return lstrcatW(d, s); }

LPWSTR WINAPI StrCpyNW(LPWSTR d, LPCWSTR s, int n) {
    if (d == NULL || n <= 0) return d;
    int i = 0;
    for (; s != NULL && i < n - 1 && s[i]; i++) d[i] = s[i];
    d[i] = 0;
    return d;
}

LPWSTR WINAPI StrCatBuffW(LPWSTR d, LPCWSTR s, int n) {
    if (d == NULL || n <= 0) return d;
    int l = len_w(d);
    if (l < n) StrCpyNW(d + l, s, n - l);
    return d;
}

LPWSTR WINAPI StrDupW(LPCWSTR s) {
    if (s == NULL) return NULL;
    int n = len_w(s);
    LPWSTR d = LocalAlloc(LMEM_FIXED, ((SIZE_T)n + 1) * sizeof(WCHAR));
    if (d != NULL) CopyMemory(d, s, ((SIZE_T)n + 1) * sizeof(WCHAR));
    return d;
}

LPSTR WINAPI StrDupA(LPCSTR s) {
    if (s == NULL) return NULL;
    int n = len_a(s);
    LPSTR d = LocalAlloc(LMEM_FIXED, (SIZE_T)n + 1);
    if (d != NULL) CopyMemory(d, s, (SIZE_T)n + 1);
    return d;
}

BOOL WINAPI StrToIntExW(LPCWSTR s, STIF_FLAGS flags, int *out) {
    if (s == NULL || out == NULL) return FALSE;
    while (*s == ' ' || *s == '\t') s++;
    BOOL neg = FALSE;
    if (*s == '-' || *s == '+') neg = *s++ == '-';
    unsigned long long v = 0;
    BOOL any = FALSE;
    if ((flags & STIF_SUPPORT_HEX) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        for (;; s++) {
            int d = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'f' ? *s - 'a' + 10 : *s >= 'A' && *s <= 'F' ? *s - 'A' + 10 : -1;
            if (d < 0) break;
            v = (v * 16 + (unsigned)d) & 0xffffffffu;
            any = TRUE;
        }
    } else {
        for (; *s >= '0' && *s <= '9'; s++) { v = (v * 10 + (unsigned)(*s - '0')) & 0xffffffffu; any = TRUE; }
    }
    *out = neg ? -(int)v : (int)v;
    return any;
}

int WINAPI StrToIntW(LPCWSTR s) {
    int v = 0;
    StrToIntExW(s, STIF_DEFAULT, &v);
    return v;
}

int WINAPI StrToIntA(LPCSTR s) {
    WCHAR w[32];
    MultiByteToWideChar(CP_ACP, 0, s != NULL ? s : "", -1, w, 32);
    w[31] = 0;
    return StrToIntW(w);
}

BOOL WINAPI StrTrimW(LPWSTR s, LPCWSTR trim) {
    if (s == NULL || trim == NULL) return FALSE;
    int n = len_w(s), a = 0, b = n;
    while (a < b && StrChrW(trim, s[a])) a++;
    while (b > a && StrChrW(trim, s[b - 1])) b--;
    if (a == 0 && b == n) return FALSE;
    MoveMemory(s, s + a, (size_t)(b - a) * sizeof(WCHAR));
    s[b - a] = 0;
    return TRUE;
}

LPWSTR WINAPI StrFormatByteSizeW(LONGLONG size, LPWSTR out, UINT n) {
    static const WCHAR *const units[] = { L"bytes", L"KB", L"MB", L"GB", L"TB" };
    if (out == NULL || n == 0) return out;
    int u = 0;
    LONGLONG whole = size, tenth = 0;
    while (whole >= 1024 && u < 4) { tenth = (whole % 1024) * 10 / 1024; whole /= 1024; u++; }
    WCHAR tmp[64];
    if (u == 0) wsprintfW(tmp, L"%d %s", (int)whole, units[u]);
    else wsprintfW(tmp, L"%d,%d %s", (int)whole, (int)tenth, units[u]);
    StrCpyNW(out, tmp, (int)n);
    return out;
}

/* Como wsprintf, con tamaño máximo (wsprintf llega hasta 1024 letras). */
int WINAPI wvnsprintfW(LPWSTR out, int n, LPCWSTR fmt, va_list ap) {
    if (out == NULL || n <= 0) return -1;
    WCHAR tmp[1025];
    int len = wvsprintfW(tmp, fmt, ap);
    if (len < 0) len = 0;
    if (len >= n) {
        StrCpyNW(out, tmp, n);
        return -1;
    }
    CopyMemory(out, tmp, ((size_t)len + 1) * sizeof(WCHAR));
    return len;
}

int WINAPIV wnsprintfW(LPWSTR out, int n, LPCWSTR fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = wvnsprintfW(out, n, fmt, ap);
    va_end(ap);
    return r;
}

int WINAPI wvnsprintfA(LPSTR out, int n, LPCSTR fmt, va_list ap) {
    if (out == NULL || n <= 0) return -1;
    char tmp[1025];
    int len = wvsprintfA(tmp, fmt, ap);
    if (len < 0) len = 0;
    int k = min(len, n - 1);
    CopyMemory(out, tmp, (size_t)k);
    out[k] = 0;
    return len >= n ? -1 : len;
}

int WINAPIV wnsprintfA(LPSTR out, int n, LPCSTR fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = wvnsprintfA(out, n, fmt, ap);
    va_end(ap);
    return r;
}

/* ---- Rutas de archivos ---- */

static BOOL slash(WCHAR c) { return c == '\\' || c == '/'; }

LPWSTR WINAPI PathFindFileNameW(LPCWSTR p) {
    if (p == NULL) return NULL;
    LPCWSTR name = p;
    for (LPCWSTR q = p; *q; q++) {
        if ((slash(*q) || *q == ':') && q[1] && !slash(q[1])) name = q + 1;
    }
    return (LPWSTR)name;
}

LPSTR WINAPI PathFindFileNameA(LPCSTR p) {
    if (p == NULL) return NULL;
    LPCSTR name = p;
    for (LPCSTR q = p; *q; q++) if ((*q == '\\' || *q == '/' || *q == ':') && q[1] && q[1] != '\\' && q[1] != '/') name = q + 1;
    return (LPSTR)name;
}

LPWSTR WINAPI PathFindExtensionW(LPCWSTR p) {
    if (p == NULL) return NULL;
    LPCWSTR dot = NULL;
    for (; *p; p++) {
        if (slash(*p) || *p == ' ') dot = NULL;
        else if (*p == '.') dot = p;
    }
    return (LPWSTR)(dot != NULL ? dot : p);
}

LPSTR WINAPI PathFindExtensionA(LPCSTR p) {
    if (p == NULL) return NULL;
    LPCSTR dot = NULL;
    for (; *p; p++) {
        if (*p == '\\' || *p == '/' || *p == ' ') dot = NULL;
        else if (*p == '.') dot = p;
    }
    return (LPSTR)(dot != NULL ? dot : p);
}

BOOL WINAPI PathRemoveFileSpecW(LPWSTR p) {
    if (p == NULL) return FALSE;
    LPWSTR name = PathFindFileNameW(p);
    if (name == p) {
        if (p[0]) { p[0] = 0; return TRUE; }
        return FALSE;
    }
    LPWSTR cut = name - 1;
    /* "C:\archivo" queda "C:\"; "\archivo" queda "\". */
    if (cut == p || (cut == p + 2 && p[1] == ':')) cut++;
    BOOL changed = *cut != 0;
    *cut = 0;
    return changed;
}

BOOL WINAPI PathRemoveFileSpecA(LPSTR p) {
    if (p == NULL) return FALSE;
    LPSTR name = PathFindFileNameA(p);
    if (name == p) { if (p[0]) { p[0] = 0; return TRUE; } return FALSE; }
    LPSTR cut = name - 1;
    if (cut == p || (cut == p + 2 && p[1] == ':')) cut++;
    BOOL changed = *cut != 0;
    *cut = 0;
    return changed;
}

void WINAPI PathRemoveExtensionW(LPWSTR p) {
    if (p != NULL) *PathFindExtensionW(p) = 0;
}

BOOL WINAPI PathRenameExtensionW(LPWSTR p, LPCWSTR ext) {
    if (p == NULL || ext == NULL) return FALSE;
    LPWSTR e = PathFindExtensionW(p);
    if ((e - p) + len_w(ext) >= MAX_PATH) return FALSE;
    lstrcpyW(e, ext);
    return TRUE;
}

BOOL WINAPI PathAddExtensionW(LPWSTR p, LPCWSTR ext) {
    if (p == NULL || *PathFindExtensionW(p)) return FALSE;
    if (ext == NULL || !*ext) ext = L".exe";
    if (len_w(p) + len_w(ext) >= MAX_PATH) return FALSE;
    lstrcatW(p, ext);
    return TRUE;
}

LPWSTR WINAPI PathAddBackslashW(LPWSTR p) {
    if (p == NULL) return NULL;
    int n = len_w(p);
    if (n >= MAX_PATH - 1) return NULL;
    if (n > 0 && !slash(p[n - 1])) { p[n++] = '\\'; p[n] = 0; }
    return p + n;
}

LPWSTR WINAPI PathRemoveBackslashW(LPWSTR p) {
    if (p == NULL) return NULL;
    int n = len_w(p);
    if (n > 1 && slash(p[n - 1]) && !(n == 3 && p[1] == ':')) p[--n] = 0;
    return p + (n > 0 ? n - 1 : 0);
}

BOOL WINAPI PathIsRelativeW(LPCWSTR p) {
    if (p == NULL || !*p) return TRUE;
    return !(slash(p[0]) || (p[0] && p[1] == ':'));
}

BOOL WINAPI PathIsRelativeA(LPCSTR p) {
    if (p == NULL || !*p) return TRUE;
    return !(p[0] == '\\' || p[0] == '/' || (p[0] && p[1] == ':'));
}

BOOL WINAPI PathIsRootW(LPCWSTR p) {
    if (p == NULL) return FALSE;
    if (slash(p[0]) && !p[1]) return TRUE;
    return p[0] && p[1] == ':' && slash(p[2]) && !p[3];
}

BOOL WINAPI PathIsFileSpecW(LPCWSTR p) {
    if (p == NULL) return FALSE;
    for (; *p; p++) if (slash(*p) || *p == ':') return FALSE;
    return TRUE;
}

LPWSTR WINAPI PathCombineW(LPWSTR out, LPCWSTR dir, LPCWSTR file) {
    if (out == NULL || (dir == NULL && file == NULL)) return NULL;
    WCHAR tmp[MAX_PATH];
    if (file != NULL && !PathIsRelativeW(file)) {
        if (len_w(file) >= MAX_PATH) return NULL;
        lstrcpyW(tmp, file);
    } else {
        if (dir == NULL) dir = L"";
        if (file == NULL) file = L"";
        if (len_w(dir) + len_w(file) + 2 > MAX_PATH) { out[0] = 0; return NULL; }
        lstrcpyW(tmp, dir);
        if (*file && *tmp) PathAddBackslashW(tmp);
        lstrcatW(tmp, file);
    }
    lstrcpyW(out, tmp);
    return out;
}

BOOL WINAPI PathAppendW(LPWSTR p, LPCWSTR more) {
    if (p == NULL || more == NULL) return FALSE;
    while (slash(*more)) more++;
    return PathCombineW(p, p, more) != NULL;
}

BOOL WINAPI PathAppendA(LPSTR p, LPCSTR more) {
    if (p == NULL || more == NULL) return FALSE;
    WCHAR a[MAX_PATH], b[MAX_PATH];
    MultiByteToWideChar(CP_ACP, 0, p, -1, a, MAX_PATH);
    MultiByteToWideChar(CP_ACP, 0, more, -1, b, MAX_PATH);
    a[MAX_PATH - 1] = b[MAX_PATH - 1] = 0;
    if (!PathAppendW(a, b)) return FALSE;
    return WideCharToMultiByte(CP_ACP, 0, a, -1, p, MAX_PATH, NULL, NULL) > 0;
}

LPSTR WINAPI PathCombineA(LPSTR out, LPCSTR dir, LPCSTR file) {
    if (out == NULL) return NULL;
    WCHAR a[MAX_PATH] = { 0 }, b[MAX_PATH] = { 0 }, r[MAX_PATH];
    if (dir) MultiByteToWideChar(CP_ACP, 0, dir, -1, a, MAX_PATH);
    if (file) MultiByteToWideChar(CP_ACP, 0, file, -1, b, MAX_PATH);
    a[MAX_PATH - 1] = b[MAX_PATH - 1] = 0;
    if (!PathCombineW(r, dir ? a : NULL, file ? b : NULL)) { out[0] = 0; return NULL; }
    WideCharToMultiByte(CP_ACP, 0, r, -1, out, MAX_PATH, NULL, NULL);
    return out;
}

BOOL WINAPI PathFileExistsW(LPCWSTR p) { return p != NULL && GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }
BOOL WINAPI PathFileExistsA(LPCSTR p) { return p != NULL && GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES; }

BOOL WINAPI PathIsDirectoryW(LPCWSTR p) {
    DWORD a = p != NULL ? GetFileAttributesW(p) : INVALID_FILE_ATTRIBUTES;
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) ? FILE_ATTRIBUTE_DIRECTORY : FALSE;
}

void WINAPI PathStripPathW(LPWSTR p) {
    if (p == NULL) return;
    LPWSTR name = PathFindFileNameW(p);
    if (name != p) MoveMemory(p, name, ((size_t)len_w(name) + 1) * sizeof(WCHAR));
}

BOOL WINAPI PathStripToRootW(LPWSTR p) {
    if (p == NULL) return FALSE;
    if (p[0] && p[1] == ':') { p[2] = slash(p[2]) ? '\\' : 0; if (p[2]) p[3] = 0; return TRUE; }
    if (slash(p[0])) { p[1] = 0; return TRUE; }
    return FALSE;
}

LPWSTR WINAPI PathSkipRootW(LPCWSTR p) {
    if (p == NULL) return NULL;
    if (p[0] && p[1] == ':' && slash(p[2])) return (LPWSTR)p + 3;
    if (slash(p[0]) && !slash(p[1])) return (LPWSTR)p + 1;
    return NULL;
}

LPWSTR WINAPI PathGetArgsW(LPCWSTR p) {
    if (p == NULL) return NULL;
    BOOL quoted = FALSE;
    for (; *p; p++) {
        if (*p == '"') quoted = !quoted;
        else if (*p == ' ' && !quoted) return (LPWSTR)p + 1;
    }
    return (LPWSTR)p;
}

void WINAPI PathUnquoteSpacesW(LPWSTR p) {
    if (p == NULL || p[0] != '"') return;
    int n = len_w(p);
    if (n >= 2 && p[n - 1] == '"') {
        MoveMemory(p, p + 1, (size_t)(n - 2) * sizeof(WCHAR));
        p[n - 2] = 0;
    }
}

void WINAPI PathQuoteSpacesW(LPWSTR p) {
    if (p == NULL || !StrChrW(p, ' ')) return;
    int n = len_w(p);
    if (n + 3 > MAX_PATH) return;
    MoveMemory(p + 1, p, ((size_t)n + 1) * sizeof(WCHAR));
    p[0] = '"';
    p[n + 1] = '"';
    p[n + 2] = 0;
}

/* ¿name cabe en el patrón (con * y ?; varios separados por ';')? */
static BOOL match(LPCWSTR name, LPCWSTR pat, int plen) {
    if (plen == 0) return *name == 0;
    if (*pat == '*') {
        for (LPCWSTR n = name;; n++) {
            if (match(n, pat + 1, plen - 1)) return TRUE;
            if (!*n) return FALSE;
        }
    }
    if (!*name) return FALSE;
    if (*pat != '?' && up_w(*pat) != up_w(*name)) return FALSE;
    return match(name + 1, pat + 1, plen - 1);
}

BOOL WINAPI PathMatchSpecW(LPCWSTR name, LPCWSTR spec) {
    if (name == NULL || spec == NULL) return FALSE;
    if (!lstrcmpW(spec, L"*.*")) return TRUE;
    while (*spec) {
        while (*spec == ' ' || *spec == ';') spec++;
        int n = 0;
        while (spec[n] && spec[n] != ';') n++;
        int k = n;
        while (k > 0 && spec[k - 1] == ' ') k--;
        if (k > 0 && match(name, spec, k)) return TRUE;
        spec += n;
    }
    return FALSE;
}

/* Corta una ruta larga con "..." para que quepa en max letras. */
BOOL WINAPI PathCompactPathExW(LPWSTR out, LPCWSTR p, UINT max, DWORD flags) {
    (void)flags;
    if (out == NULL || p == NULL || max == 0) return FALSE;
    int n = len_w(p);
    if ((UINT)n < max) { lstrcpyW(out, p); return TRUE; }
    LPCWSTR name = PathFindFileNameW(p);
    int nl = len_w(name);
    if ((UINT)nl + 4 >= max) { StrCpyNW(out, name, (int)max); return TRUE; }
    int head = (int)max - 4 - nl;
    StrCpyNW(out, p, head + 1);
    lstrcatW(out, L"...");
    lstrcatW(out, name - 1);
    return TRUE;
}

/* ---- Registro ---- */

DWORD WINAPI SHDeleteKeyW(HKEY key, LPCWSTR sub) { return RegDeleteTreeW(key, sub); }

DWORD WINAPI SHGetValueW(HKEY key, LPCWSTR sub, LPCWSTR value, DWORD *type, void *data, DWORD *size) {
    return RegGetValueW(key, sub, value, RRF_RT_ANY | RRF_NOEXPAND, type, data, size);
}

DWORD WINAPI SHSetValueW(HKEY key, LPCWSTR sub, LPCWSTR value, DWORD type, LPCVOID data, DWORD size) {
    HKEY k;
    LSTATUS st = RegCreateKeyExW(key, sub, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL);
    if (st != ERROR_SUCCESS) return st;
    st = RegSetValueExW(k, value, 0, type, data, size);
    RegCloseKey(k);
    return st;
}
