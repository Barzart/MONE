/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* user32.dll de MONE: las funciones de texto que usan los programas de
 * consola (cmd.exe, 7-Zip) y, en ventanas.c, las ventanas. */
#define WINUSERAPI
#include <windows.h>

void mone_windows_init(void);

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) mone_windows_init();
    return TRUE;
}

/* ---- Letras ---- */

static WORD ctype1(WCHAR c) {
    WORD t = 0;
    GetStringTypeW(CT_CTYPE1, &c, 1, &t);
    return t;
}

BOOL WINAPI IsCharAlphaW(WCHAR c) { return (ctype1(c) & C1_ALPHA) != 0; }
BOOL WINAPI IsCharAlphaNumericW(WCHAR c) { return (ctype1(c) & (C1_ALPHA | C1_DIGIT)) != 0; }
BOOL WINAPI IsCharUpperW(WCHAR c) { return (ctype1(c) & C1_UPPER) != 0; }
BOOL WINAPI IsCharLowerW(WCHAR c) { return (ctype1(c) & C1_LOWER) != 0; }

static WCHAR map_char(WCHAR c, DWORD flags) {
    WCHAR r = c;
    LCMapStringW(LOCALE_USER_DEFAULT, flags, &c, 1, &r, 1);
    return r;
}

DWORD WINAPI CharUpperBuffW(LPWSTR s, DWORD len) {
    if (s == NULL || len == 0) return 0;
    return (DWORD)LCMapStringW(LOCALE_USER_DEFAULT, LCMAP_UPPERCASE, s, (int)len, s, (int)len);
}

DWORD WINAPI CharLowerBuffW(LPWSTR s, DWORD len) {
    if (s == NULL || len == 0) return 0;
    return (DWORD)LCMapStringW(LOCALE_USER_DEFAULT, LCMAP_LOWERCASE, s, (int)len, s, (int)len);
}

/* Con un número menor a 0x10000 cambia una sola letra; si no, la cadena. */
LPWSTR WINAPI CharUpperW(LPWSTR s) {
    if (((ULONG_PTR)s >> 16) == 0) return (LPWSTR)(ULONG_PTR)map_char((WCHAR)(ULONG_PTR)s, LCMAP_UPPERCASE);
    CharUpperBuffW(s, lstrlenW(s));
    return s;
}

LPWSTR WINAPI CharLowerW(LPWSTR s) {
    if (((ULONG_PTR)s >> 16) == 0) return (LPWSTR)(ULONG_PTR)map_char((WCHAR)(ULONG_PTR)s, LCMAP_LOWERCASE);
    CharLowerBuffW(s, lstrlenW(s));
    return s;
}

LPSTR WINAPI CharNextExA(WORD cp, LPCSTR p, DWORD flags) {
    (void)flags;
    if (*p == 0) return (LPSTR)p;
    if (IsDBCSLeadByteEx(cp, (BYTE)*p) && p[1] != 0) return (LPSTR)(p + 2);
    return (LPSTR)(p + 1);
}

LPSTR WINAPI CharNextA(LPCSTR p) { return CharNextExA(CP_ACP, p, 0); }

LPSTR WINAPI CharPrevExA(WORD cp, LPCSTR start, LPCSTR p, DWORD flags) {
    (void)flags;
    while (*start && start < p) {
        LPCSTR next = CharNextExA(cp, start, 0);
        if (next >= p) break;
        start = next;
    }
    return (LPSTR)start;
}

LPSTR WINAPI CharPrevA(LPCSTR start, LPCSTR p) { return CharPrevExA(CP_ACP, start, p, 0); }

LPWSTR WINAPI CharNextW(LPCWSTR p) { return (LPWSTR)(*p ? p + 1 : p); }
LPWSTR WINAPI CharPrevW(LPCWSTR start, LPCWSTR p) { return (LPWSTR)(p > start ? p - 1 : start); }

/* ---- Textos de los recursos del programa ---- */

/* Los textos van de 16 en 16: el bloque (id / 16 + 1) guarda 16 cadenas,
 * cada una con su largo delante. Con len 0 se devuelve un puntero de solo
 * lectura al texto. */
int WINAPI LoadStringW(HINSTANCE inst, UINT id, LPWSTR buf, int len) {
    if (buf == NULL) return 0;
    HRSRC res = FindResourceW(inst, MAKEINTRESOURCEW((LOWORD(id) >> 4) + 1), (LPCWSTR)RT_STRING);
    if (res == NULL) { if (len > 0) buf[0] = 0; return 0; }
    HGLOBAL data = LoadResource(inst, res);
    DWORD size = SizeofResource(inst, res);
    const WCHAR *p = data, *end = (const WCHAR *)((const BYTE *)data + size);
    if (p == NULL) { if (len > 0) buf[0] = 0; return 0; }
    for (UINT i = 0; i < (id & 0x0f); i++) {
        if (p >= end) { if (len > 0) buf[0] = 0; return 0; }
        p += *p + 1;
    }
    if (p >= end || p + *p + 1 > end) { if (len > 0) buf[0] = 0; return 0; }
    int n = *p;
    if (len == 0) {
        *(const WCHAR **)buf = p + 1;
        return n;
    }
    if (len < 0) return 0;
    if (n > len - 1) n = len - 1;
    for (int i = 0; i < n; i++) buf[i] = p[1 + i];
    buf[n] = 0;
    return n;
}

int WINAPI LoadStringA(HINSTANCE inst, UINT id, LPSTR buf, int len) {
    if (buf == NULL || len <= 0) return 0;
    const WCHAR *p;
    int n = LoadStringW(inst, id, (LPWSTR)&p, 0);
    if (n == 0) { buf[0] = 0; return 0; }
    int r = WideCharToMultiByte(CP_ACP, 0, p, n, buf, len - 1, NULL, NULL);
    buf[r] = 0;
    return r;
}

/* ---- wsprintf: como printf, pero limitado a 1024 letras ---- */

#define WSPRINTF_MAX 1024

struct out { WCHAR *buf; int pos; int max; };

static void put(struct out *o, WCHAR c) {
    if (o->pos < o->max - 1) o->buf[o->pos] = c;
    o->pos++;
}

static void put_number(struct out *o, unsigned long long v, int base, BOOL upper, BOOL neg,
                       BOOL left, BOOL zero, BOOL prefix, int width, int prec) {
    WCHAR digits[32];
    int n = 0;
    const char *set = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    if (v == 0 && prec != 0) digits[n++] = '0';
    while (v != 0) { digits[n++] = set[v % base]; v /= base; }
    int zeros = prec > n ? prec - n : 0;
    int extra = (neg ? 1 : 0) + (prefix && base == 16 ? 2 : 0);
    int pad = width - n - zeros - extra;
    if (zero && !left && prec < 0) { zeros += pad > 0 ? pad : 0; pad = 0; }
    if (!left) while (pad-- > 0) put(o, ' ');
    if (neg) put(o, '-');
    if (prefix && base == 16) { put(o, '0'); put(o, upper ? 'X' : 'x'); }
    while (zeros-- > 0) put(o, '0');
    while (n > 0) put(o, digits[--n]);
    if (left) while (pad-- > 0) put(o, ' ');
}

static int format(WCHAR *buf, const void *fmt_any, BOOL wide_fmt, va_list ap, BOOL wide_api) {
    struct out o = { buf, 0, WSPRINTF_MAX };
    const WCHAR *fw = fmt_any;
    const char *fa = fmt_any;
#define CH(i) (wide_fmt ? fw[i] : (WCHAR)(unsigned char)fa[i])
    int i = 0;
    while (CH(i) != 0) {
        WCHAR c = CH(i++);
        if (c != '%') { put(&o, c); continue; }
        if (CH(i) == '%') { put(&o, '%'); i++; continue; }
        BOOL left = FALSE, zero = FALSE, prefix = FALSE;
        for (;; i++) {
            if (CH(i) == '-') left = TRUE;
            else if (CH(i) == '0') zero = TRUE;
            else if (CH(i) == '#') prefix = TRUE;
            else break;
        }
        int width = 0, prec = -1;
        while (CH(i) >= '0' && CH(i) <= '9') width = width * 10 + (CH(i++) - '0');
        if (CH(i) == '.') {
            i++; prec = 0;
            while (CH(i) >= '0' && CH(i) <= '9') prec = prec * 10 + (CH(i++) - '0');
        }
        int size = 0; /* 0 normal, 1 largo (l, w), 2 corto (h), 3 64 bits */
        if (CH(i) == 'I' && CH(i + 1) == '6' && CH(i + 2) == '4') { size = 3; i += 3; }
        else if (CH(i) == 'l' || CH(i) == 'w') { size = 1; i++; }
        else if (CH(i) == 'h') { size = 2; i++; }
        WCHAR t = CH(i);
        if (t == 0) break;
        i++;
        switch (t) {
        case 'c': case 'C': {
            BOOL wide = (t == 'c') == (wide_api != FALSE);
            if (size == 1) wide = TRUE; else if (size == 2) wide = FALSE;
            WCHAR ch = (WCHAR)va_arg(ap, int);
            if (!wide) ch = (WCHAR)(unsigned char)ch;
            int pad = width - 1;
            if (!left) while (pad-- > 0) put(&o, ' ');
            put(&o, ch);
            if (left) while (pad-- > 0) put(&o, ' ');
            break;
        }
        case 's': case 'S': {
            BOOL wide = (t == 's') == (wide_api != FALSE);
            if (size == 1) wide = TRUE; else if (size == 2) wide = FALSE;
            const void *s = va_arg(ap, const void *);
            if (s == NULL) { s = wide ? (const void *)L"(null)" : (const void *)"(null)"; }
            int n = 0;
            if (wide) { while (((const WCHAR *)s)[n] && (prec < 0 || n < prec)) n++; }
            else { while (((const char *)s)[n] && (prec < 0 || n < prec)) n++; }
            int pad = width - n;
            if (!left) while (pad-- > 0) put(&o, ' ');
            for (int k = 0; k < n; k++)
                put(&o, wide ? ((const WCHAR *)s)[k] : (WCHAR)((const unsigned char *)s)[k]);
            if (left) while (pad-- > 0) put(&o, ' ');
            break;
        }
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'p': {
            unsigned long long v;
            BOOL neg = FALSE;
            if (t == 'p') { v = (ULONG_PTR)va_arg(ap, void *); size = 3; if (prec < 0) prec = 16; }
            else if (size == 3) v = va_arg(ap, unsigned long long);
            else v = va_arg(ap, unsigned int);
            if (t == 'd' || t == 'i') {
                long long sv = size == 3 ? (long long)v : (long long)(int)v;
                if (size == 2) sv = (short)sv;
                if (sv < 0) { neg = TRUE; v = (unsigned long long)(-sv); } else v = (unsigned long long)sv;
            } else if (size == 2) v = (unsigned short)v;
            put_number(&o, v, (t == 'x' || t == 'X' || t == 'p') ? 16 : 10, t == 'X' || t == 'p',
                       neg, left, zero, prefix, width, prec);
            break;
        }
        default:
            put(&o, t);
            break;
        }
    }
#undef CH
    int n = o.pos < o.max - 1 ? o.pos : o.max - 1;
    buf[n] = 0;
    return n;
}

int WINAPI wvsprintfW(LPWSTR buf, LPCWSTR fmt, va_list ap) { return format(buf, fmt, TRUE, ap, TRUE); }

int WINAPIV wsprintfW(LPWSTR buf, LPCWSTR fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = wvsprintfW(buf, fmt, ap);
    va_end(ap);
    return r;
}

int WINAPI wvsprintfA(LPSTR buf, LPCSTR fmt, va_list ap) {
    WCHAR tmp[WSPRINTF_MAX];
    int n = format(tmp, fmt, FALSE, ap, FALSE);
    int r = WideCharToMultiByte(CP_ACP, 0, tmp, n, buf, WSPRINTF_MAX - 1, NULL, NULL);
    buf[r] = 0;
    return r;
}

int WINAPIV wsprintfA(LPSTR buf, LPCSTR fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = wvsprintfA(buf, fmt, ap);
    va_end(ap);
    return r;
}

/* ---- Ventanas: todavía no hay. ---- */

/* Si no hay pantalla gráfica, el mensaje va a la consola (ventanas.c). */
int mone_msgbox_console(LPCWSTR text, LPCWSTR caption) {
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    DWORD done;
    if (caption) { WriteConsoleW(err, caption, lstrlenW(caption), &done, NULL); WriteConsoleW(err, L": ", 2, &done, NULL); }
    if (text) WriteConsoleW(err, text, lstrlenW(text), &done, NULL);
    WriteConsoleW(err, L"\r\n", 2, &done, NULL);
    return IDOK;
}
