/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* El corazón HTTP/HTTPS que comparten winhttp.dll y wininet.dll de MONE.
 * Se incluye en un solo archivo de cada DLL (todo es static).
 *
 * Cómo trabaja:
 *  - Una petición por conexión, en HTTP/1.0 con "Connection: close" (así el
 *    servidor no manda trozos ni deja la conexión abierta). Si aun así
 *    llegan trozos (chunked), se entienden.
 *  - HTTPS: la conexión TCP la cifra el kernel con TLS 1.3 (MoneSocketTls de
 *    ws2_32) y el kernel revisa el certificado. No hay forma de saltarse esa
 *    revisión: las opciones para "ignorar errores de certificado" se niegan.
 *  - Redirecciones: hasta 10, nunca de https a http (se devuelve la
 *    respuesta 3xx tal cual, como hace Windows por omisión).
 *  - Lo que manda el servidor se revisa: cabeceras de hasta 16 KB, un solo
 *    Content-Length (o varios iguales), tamaños de trozo válidos y, si la
 *    conexión se corta antes de Content-Length, es un error (no se entrega
 *    un archivo a medias como si estuviera completo).
 *  - Lo que pide el programa también: nada de saltos de línea en la ruta, el
 *    servidor o las cabeceras (así no se puede colar otra petición). */
#ifndef MONE_HTTPCORE_H
#define MONE_HTTPCORE_H

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include "monenet.h"
#include "minic.h"

int WSAAPI MoneSocketTls(SOCKET s, const char *host, DWORD *cert_why);

/* Errores (iguales en WinHTTP y WinINet). */
#define HC_E_TIMEOUT           12002
#define HC_E_INVALID_URL       12005
#define HC_E_BAD_SCHEME        12006
#define HC_E_NAME_NOT_RESOLVED 12007
#define HC_E_BAD_OPTION        12009
#define HC_E_INCORRECT_HANDLE  12018
#define HC_E_BAD_STATE         12019
#define HC_E_CANNOT_CONNECT    12029
#define HC_E_CONNECTION        12030
#define HC_E_CERT_DATE         12037
#define HC_E_CERT_CN           12038
#define HC_E_INVALID_CA        12045
#define HC_E_CERT_ERRORS       12055   /* WinINet: ERROR_INTERNET_SEC_CERT_ERRORS */
#define HC_E_HEADER_NOT_FOUND  12150
#define HC_E_INVALID_RESPONSE  12152
#define HC_E_SECURE_FAILURE    12175

#define HC_BUF       16384
#define HC_MAX_HEAD  65536
#define HC_MAX_EXTRA 16384
#define HC_MAX_BODY_COPY (1u << 20)   /* Cuerpo guardado para repetirlo en 307/308. */
#define HC_MAX_REDIRECTS 10

enum { HC_NONE, HC_LENGTH, HC_CHUNKED, HC_CLOSE };

struct hc {
    /* Petición. */
    char method[16];
    char host[256];
    USHORT port;
    BOOL secure;
    char *path;
    char *agent;
    char *extra;          /* Cabeceras del programa, cada una con \r\n. */
    DWORD extra_len;
    BOOL no_redirect;
    DWORD connect_ms, send_ms, recv_ms;
    char *body;           /* Copia del cuerpo (para redirecciones 307/308). */
    DWORD body_len;
    BOOL body_partial;    /* Se mandó con WriteData: no se puede repetir. */
    DWORD total_len, written;
    int redirects;
    BOOL sent, received;
    /* Conexión. */
    SOCKET s;
    /* Respuesta. */
    char *raw;            /* Línea de estado + cabeceras, cada una con \r\n. */
    DWORD raw_len;
    int status;
    char version[12];
    int mode;
    ULONGLONG left;
    BOOL eof, chunk_started;
    char *buf;
    DWORD bpos, blen;
};

/* ---- Memoria y texto ---- */

static void *hc_alloc(SIZE_T n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n); }
static void hc_free(void *p) { if (p != NULL) HeapFree(GetProcessHeap(), 0, p); }

static char hc_lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static BOOL hc_ieq(const char *a, const char *b, DWORD n) {
    for (DWORD i = 0; i < n; i++)
        if (hc_lower(a[i]) != hc_lower(b[i])) return FALSE;
    return TRUE;
}

static char *hc_strndup(const char *s, DWORD n) {
    char *d = hc_alloc(n + 1);
    if (d != NULL) memcpy(d, s, n);
    return d;
}

static char *hc_strdup(const char *s) { return hc_strndup(s, (DWORD)strlen(s)); }

static int hc_utoa(ULONGLONG v, char *out) {
    char t[24];
    int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    for (int i = 0; i < n; i++) out[i] = t[n - 1 - i];
    out[n] = 0;
    return n;
}

/* Texto ancho (UTF-16) -> UTF-8 en memoria nueva. len < 0: hasta el cero. */
static char *hc_wtoa(const WCHAR *w, int len) {
    if (w == NULL) return NULL;
    if (len < 0) len = (int)wcslen((const unsigned short *)w);
    if (len == 0) return hc_alloc(1);
    int n = WideCharToMultiByte(CP_UTF8, 0, w, len, NULL, 0, NULL, NULL);
    if (n <= 0) return NULL;
    char *a = hc_alloc((SIZE_T)n + 1);
    if (a != NULL) WideCharToMultiByte(CP_UTF8, 0, w, len, a, n, NULL, NULL);
    return a;
}

/* ---- Lo que pide el programa ---- */

static BOOL hc_host_ok(const char *h) {
    size_t n = strlen(h);
    if (n == 0 || n > 253) return FALSE;
    for (size_t i = 0; i < n; i++) {
        char c = h[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-'))
            return FALSE;
    }
    return TRUE;
}

static BOOL hc_token_ok(const char *t, DWORD n) {
    if (n == 0) return FALSE;
    for (DWORD i = 0; i < n; i++) {
        unsigned char c = (unsigned char)t[i];
        if (c <= ' ' || c >= 0x7f || c == ':' || c == '(' || c == ')' || c == '<' || c == '>' || c == '@'
         || c == ',' || c == ';' || c == '\\' || c == '"' || c == '/' || c == '[' || c == ']' || c == '?'
         || c == '=' || c == '{' || c == '}')
            return FALSE;
    }
    return TRUE;
}

/* Ruta: sin caracteres de control; los espacios se escriben %20. */
static char *hc_clean_path(const char *p) {
    if (p == NULL || *p == 0) return hc_strdup("/");
    size_t n = strlen(p), spaces = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c < ' ' || c == 0x7f) return NULL;
        if (c == ' ') spaces++;
    }
    if (n + spaces * 2 > 8192) return NULL;
    BOOL slash = p[0] != '/' && p[0] != '*';
    char *d = hc_alloc(n + spaces * 2 + 2);
    if (d == NULL) return NULL;
    size_t j = 0;
    if (slash) d[j++] = '/';
    for (size_t i = 0; i < n; i++) {
        if (p[i] == '#') break;   /* El fragmento no se manda. */
        if (p[i] == ' ') { d[j++] = '%'; d[j++] = '2'; d[j++] = '0'; }
        else d[j++] = p[i];
    }
    d[j] = 0;
    return d;
}

static const char *const hc_managed[] = { "host", "content-length", "connection", "transfer-encoding", "keep-alive", "upgrade", "te" };

/* Busca la cabecera "name" en extra; devuelve el comienzo de su línea. */
static char *hc_extra_find(struct hc *h, const char *name, DWORD nlen, DWORD *line_len) {
    DWORD i = 0;
    while (i < h->extra_len) {
        DWORD e = i;
        while (e + 1 < h->extra_len && !(h->extra[e] == '\r' && h->extra[e + 1] == '\n')) e++;
        if (e - i > nlen && h->extra[i + nlen] == ':' && hc_ieq(h->extra + i, name, nlen)) {
            *line_len = e + 2 - i;
            return h->extra + i;
        }
        i = e + 2;
    }
    return NULL;
}

#define HC_ADD_IF_NEW  0x10000000
#define HC_ADD         0x20000000
#define HC_COALESCE_C  0x40000000
#define HC_REPLACE     0x80000000
#define HC_COALESCE_S  0x01000000

/* Agrega cabeceras "Nombre: valor" separadas por \r\n o \n. */
static BOOL hc_add_headers(struct hc *h, const char *text, DWORD len, DWORD mods) {
    DWORD i = 0;
    while (i < len) {
        DWORD e = i;
        while (e < len && text[e] != '\r' && text[e] != '\n') e++;
        DWORD n = e - i;
        if (n > 0) {
            const char *line = text + i;
            DWORD colon = 0;
            while (colon < n && line[colon] != ':') colon++;
            if (colon == n || !hc_token_ok(line, colon)) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
            DWORD v = colon + 1;
            while (v < n && (line[v] == ' ' || line[v] == '\t')) v++;
            for (DWORD k = v; k < n; k++)
                if ((unsigned char)line[k] < ' ' && line[k] != '\t') { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
            BOOL managed = FALSE;
            for (unsigned m = 0; m < sizeof(hc_managed) / sizeof(hc_managed[0]); m++)
                if (strlen(hc_managed[m]) == colon && hc_ieq(line, hc_managed[m], colon)) managed = TRUE;
            if (!managed) {
                DWORD old_len;
                char *old = hc_extra_find(h, line, colon, &old_len);
                if (old != NULL && (mods & HC_ADD_IF_NEW)) goto next;
                if (old != NULL && (mods & HC_REPLACE)) {
                    memmove(old, old + old_len, h->extra_len - (DWORD)(old - h->extra) - old_len);
                    h->extra_len -= old_len;
                }
                if (v < n || !(mods & HC_REPLACE)) {
                    if (h->extra_len + n + 3 > HC_MAX_EXTRA) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
                    if (h->extra == NULL && (h->extra = hc_alloc(HC_MAX_EXTRA)) == NULL) {
                        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
                        return FALSE;
                    }
                    memcpy(h->extra + h->extra_len, line, colon + 1);
                    h->extra[h->extra_len + colon + 1] = ' ';
                    memcpy(h->extra + h->extra_len + colon + 2, line + v, n - v);
                    h->extra_len += colon + 2 + (n - v);
                    h->extra[h->extra_len++] = '\r';
                    h->extra[h->extra_len++] = '\n';
                }
            }
        }
    next:
        i = e;
        while (i < len && (text[i] == '\r' || text[i] == '\n')) i++;
    }
    return TRUE;
}

/* ---- Direcciones (URL) ---- */

/* http(s)://servidor[:puerto]/ruta  ->  partes. Sin usuario@ ni IPv6. */
static DWORD hc_parse_url(const char *url, BOOL *secure, char host[256], USHORT *port, char **path) {
    const char *p;
    if (hc_ieq(url, "https://", 8)) { *secure = TRUE; p = url + 8; }
    else if (hc_ieq(url, "http://", 7)) { *secure = FALSE; p = url + 7; }
    else {
        const char *c = url;
        while (*c && *c != ':' && *c != '/') c++;
        return *c == ':' ? HC_E_BAD_SCHEME : HC_E_INVALID_URL;
    }
    DWORD n = 0;
    while (p[n] && p[n] != '/' && p[n] != '?' && p[n] != '#' && p[n] != ':') {
        if (p[n] == '@' || p[n] == '[') return HC_E_INVALID_URL;
        n++;
    }
    if (n == 0 || n > 253) return HC_E_INVALID_URL;
    memcpy(host, p, n);
    host[n] = 0;
    if (!hc_host_ok(host)) return HC_E_INVALID_URL;
    p += n;
    *port = *secure ? 443 : 80;
    if (*p == ':') {
        p++;
        DWORD v = 0, d = 0;
        while (*p >= '0' && *p <= '9' && d < 6) { v = v * 10 + (DWORD)(*p++ - '0'); d++; }
        if (d == 0 || v == 0 || v > 65535) return HC_E_INVALID_URL;
        *port = (USHORT)v;
    }
    if (*p && *p != '/' && *p != '?' && *p != '#') return HC_E_INVALID_URL;
    char *clean;
    if (*p == '?') {
        char *t = hc_alloc(strlen(p) + 2);
        if (t == NULL) return ERROR_NOT_ENOUGH_MEMORY;
        t[0] = '/';
        memcpy(t + 1, p, strlen(p));
        clean = hc_clean_path(t);
        hc_free(t);
    } else {
        clean = hc_clean_path(*p == '#' ? "/" : p);
    }
    if (clean == NULL) return HC_E_INVALID_URL;
    *path = clean;
    return 0;
}

/* ---- Conexión ---- */

static void hc_disconnect(struct hc *h) {
    if (h->s != INVALID_SOCKET) {
        closesocket(h->s);
        h->s = INVALID_SOCKET;
    }
}

static DWORD hc_cert_error(DWORD why) {
    switch (why) {
    case MNET_CERT_EXPIRED:
    case MNET_CERT_NOTYET:    return HC_E_CERT_DATE;
    case MNET_CERT_NAME:      return HC_E_CERT_CN;
    case MNET_CERT_UNTRUSTED:
    case MNET_CERT_NOROOTS:   return HC_E_INVALID_CA;
    default:                  return HC_E_SECURE_FAILURE;
    }
}

static DWORD hc_sock_error(int wsa) {
    if (wsa == WSAETIMEDOUT) return HC_E_TIMEOUT;
    if (wsa == WSAEACCES) return ERROR_ACCESS_DENIED;   /* Cortafuegos o app aislada. */
    return HC_E_CONNECTION;
}

static DWORD hc_connect(struct hc *h) {
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(h->host, NULL, &hints, &res) != 0 || res == NULL) return HC_E_NAME_NOT_RESOLVED;
    struct sockaddr_in sa = *(struct sockaddr_in *)res->ai_addr;
    freeaddrinfo(res);
    sa.sin_port = htons(h->port);
    h->s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (h->s == INVALID_SOCKET) return WSAGetLastError() == WSAEACCES ? ERROR_ACCESS_DENIED : HC_E_CANNOT_CONNECT;
    DWORD t = h->recv_ms;
    setsockopt(h->s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&t, sizeof(t));
    t = h->send_ms;
    setsockopt(h->s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&t, sizeof(t));
    if (connect(h->s, (struct sockaddr *)&sa, sizeof(sa)) == SOCKET_ERROR) {
        int wsa = WSAGetLastError();
        hc_disconnect(h);
        if (wsa == WSAETIMEDOUT) return HC_E_TIMEOUT;
        if (wsa == WSAEACCES) return ERROR_ACCESS_DENIED;
        return HC_E_CANNOT_CONNECT;
    }
    if (h->secure) {
        DWORD why = 0;
        int e = MoneSocketTls(h->s, h->host, &why);
        if (e != 0) {
            hc_disconnect(h);
            if (e == MNET_ECERT) return hc_cert_error(why);
            if (e == MNET_ETIMEOUT) return HC_E_TIMEOUT;
            if (e == MNET_ENOMEM) return ERROR_NOT_ENOUGH_MEMORY;
            return HC_E_SECURE_FAILURE;
        }
    }
    return 0;
}

static DWORD hc_send_all(struct hc *h, const char *d, DWORD n) {
    while (n > 0) {
        int w = send(h->s, d, n > 0x10000 ? 0x10000 : (int)n, 0);
        if (w <= 0) return hc_sock_error(WSAGetLastError());
        d += w;
        n -= (DWORD)w;
    }
    return 0;
}

static void hc_reset_response(struct hc *h) {
    hc_free(h->raw);
    h->raw = NULL;
    h->raw_len = 0;
    h->status = 0;
    h->mode = HC_NONE;
    h->left = 0;
    h->eof = FALSE;
    h->chunk_started = FALSE;
    h->bpos = h->blen = 0;
    h->received = FALSE;
}

/* Conecta y manda la línea de petición, las cabeceras y "opt". */
static DWORD hc_send(struct hc *h, const void *opt, DWORD optlen, DWORD total) {
    if (total < optlen) total = optlen;
    hc_disconnect(h);
    hc_reset_response(h);
    DWORD e = hc_connect(h);
    if (e != 0) return e;
    DWORD cap = (DWORD)strlen(h->method) + (DWORD)strlen(h->path) + (DWORD)strlen(h->host)
              + (h->agent ? (DWORD)strlen(h->agent) : 0) + h->extra_len + 200;
    char *req = hc_alloc(cap);
    if (req == NULL) return ERROR_NOT_ENOUGH_MEMORY;
    DWORD n = 0;
#define PUT(s) do { const char *s_ = (s); DWORD l_ = (DWORD)strlen(s_); memcpy(req + n, s_, l_); n += l_; } while (0)
    char num[24];
    PUT(h->method); PUT(" "); PUT(h->path); PUT(" HTTP/1.0\r\nHost: "); PUT(h->host);
    if (h->port != (h->secure ? 443 : 80)) { PUT(":"); hc_utoa(h->port, num); PUT(num); }
    PUT("\r\n");
    if (h->agent != NULL && h->agent[0]) { PUT("User-Agent: "); PUT(h->agent); PUT("\r\n"); }
    DWORD dummy;
    if (hc_extra_find(h, "accept", 6, &dummy) == NULL) PUT("Accept: */*\r\n");
    BOOL needs_len = total > 0 || hc_ieq(h->method, "POST", 5) || hc_ieq(h->method, "PUT", 4);
    if (needs_len) { PUT("Content-Length: "); hc_utoa(total, num); PUT(num); PUT("\r\n"); }
    PUT("Connection: close\r\n");
    memcpy(req + n, h->extra, h->extra_len);
    n += h->extra_len;
    PUT("\r\n");
#undef PUT
    e = hc_send_all(h, req, n);
    hc_free(req);
    if (e == 0 && optlen > 0) e = hc_send_all(h, opt, optlen);
    if (e != 0) {
        hc_disconnect(h);
        return e;
    }
    if (h->body != opt) {
        hc_free(h->body);
        h->body = NULL;
        h->body_len = 0;
        if (optlen > 0 && optlen == total && optlen <= HC_MAX_BODY_COPY && (h->body = hc_alloc(optlen)) != NULL) {
            memcpy(h->body, opt, optlen);
            h->body_len = optlen;
        }
    }
    h->body_partial = total > optlen;
    h->total_len = total;
    h->written = optlen;
    h->sent = TRUE;
    return 0;
}

/* WriteData: el resto del cuerpo anunciado en SendRequest. */
static __attribute__((unused)) DWORD hc_write(struct hc *h, const void *d, DWORD n, DWORD *done) {
    if (!h->sent || h->received) return HC_E_BAD_STATE;
    if (n > h->total_len - h->written) return ERROR_INVALID_PARAMETER;
    DWORD e = hc_send_all(h, d, n);
    if (e != 0) return e;
    h->written += n;
    if (done != NULL) *done = n;
    return 0;
}

/* ---- Respuesta ---- */

/* Lee más bytes al búfer: >0 leídos, 0 el servidor cerró, <0 error. */
static int hc_fill(struct hc *h, DWORD *err) {
    if (h->bpos > 0) {
        memmove(h->buf, h->buf + h->bpos, h->blen - h->bpos);
        h->blen -= h->bpos;
        h->bpos = 0;
    }
    if (h->blen == HC_BUF) return 1;
    int r = recv(h->s, h->buf + h->blen, (int)(HC_BUF - h->blen), 0);
    if (r < 0) {
        *err = hc_sock_error(WSAGetLastError());
        return -1;
    }
    h->blen += (DWORD)r;
    return r;
}

/* Una línea del cuerpo (tamaños de trozo): sin el \r\n. */
static DWORD hc_read_line(struct hc *h, char *out, DWORD max) {
    for (;;) {
        for (DWORD i = h->bpos; i < h->blen; i++) {
            if (h->buf[i] == '\n') {
                DWORD n = i - h->bpos;
                if (n > 0 && h->buf[i - 1] == '\r') n--;
                if (n >= max) return HC_E_INVALID_RESPONSE;
                memcpy(out, h->buf + h->bpos, n);
                out[n] = 0;
                h->bpos = i + 1;
                return 0;
            }
        }
        if (h->blen - h->bpos >= max + 2) return HC_E_INVALID_RESPONSE;
        DWORD err = 0;
        int r = hc_fill(h, &err);
        if (r < 0) return err;
        if (r == 0) return HC_E_CONNECTION;
    }
}

static int hc_hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    c = hc_lower(c);
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* Lee el tamaño del trozo siguiente (y lo que termina el anterior). */
static DWORD hc_next_chunk(struct hc *h) {
    char line[256];
    DWORD e;
    if (h->chunk_started) {
        if ((e = hc_read_line(h, line, sizeof(line))) != 0) return e;
        if (line[0] != 0) return HC_E_INVALID_RESPONSE;
    }
    if ((e = hc_read_line(h, line, sizeof(line))) != 0) return e;
    ULONGLONG v = 0;
    int i = 0;
    for (; hc_hex(line[i]) >= 0; i++) {
        if (i >= 15) return HC_E_INVALID_RESPONSE;
        v = v * 16 + (ULONGLONG)hc_hex(line[i]);
    }
    if (i == 0 || (line[i] != 0 && line[i] != ';' && line[i] != ' ' && line[i] != '\t')) return HC_E_INVALID_RESPONSE;
    h->chunk_started = TRUE;
    if (v == 0) {
        /* Cabeceras finales: se leen y se ignoran. */
        for (int k = 0; k < 100; k++) {
            if ((e = hc_read_line(h, line, sizeof(line))) != 0) return e;
            if (line[0] == 0) {
                h->eof = TRUE;
                return 0;
            }
        }
        return HC_E_INVALID_RESPONSE;
    }
    h->left = v;
    return 0;
}

/* Deja datos del cuerpo en el búfer, o eof. */
static DWORD hc_prepare(struct hc *h) {
    for (;;) {
        if (h->eof) return 0;
        if (h->mode == HC_NONE) { h->eof = TRUE; continue; }
        if (h->mode == HC_LENGTH && h->left == 0) { h->eof = TRUE; continue; }
        if (h->mode == HC_CHUNKED && h->left == 0) {
            DWORD e = hc_next_chunk(h);
            if (e != 0) return e;
            continue;
        }
        if (h->blen > h->bpos) return 0;
        DWORD err = 0;
        int r = hc_fill(h, &err);
        if (r < 0) return err;
        if (r == 0) {
            if (h->mode == HC_CLOSE) { h->eof = TRUE; continue; }
            return HC_E_CONNECTION;   /* Se cortó antes de tiempo: la descarga quedó incompleta. */
        }
    }
}

static DWORD hc_usable(struct hc *h) {
    if (h->eof) return 0;
    ULONGLONG n = h->blen - h->bpos;
    if (h->mode != HC_CLOSE && n > h->left) n = h->left;
    return (DWORD)n;
}

static DWORD hc_available(struct hc *h, DWORD *n) {
    if (!h->received) return HC_E_BAD_STATE;
    DWORD e = hc_prepare(h);
    if (e != 0) return e;
    *n = hc_usable(h);
    return 0;
}

static DWORD hc_read(struct hc *h, void *dst, DWORD want, DWORD *got) {
    *got = 0;
    if (!h->received) return HC_E_BAD_STATE;
    char *d = dst;
    while (*got < want) {
        if (*got > 0 && hc_usable(h) == 0) break;   /* No esperar si ya hay algo. */
        DWORD e = hc_prepare(h);
        if (e != 0) return *got > 0 ? 0 : e;
        DWORD n = hc_usable(h);
        if (n == 0) break;
        if (n > want - *got) n = want - *got;
        memcpy(d + *got, h->buf + h->bpos, n);
        h->bpos += n;
        if (h->mode != HC_CLOSE) h->left -= n;
        *got += n;
    }
    return 0;
}

/* Busca la cabecera "name" de la respuesta, la número "index". */
static BOOL hc_header(struct hc *h, const char *name, DWORD nlen, DWORD index, const char **val, DWORD *vlen) {
    DWORD i = 0, found = 0;
    while (i < h->raw_len && h->raw[i] != '\r') i++;   /* Saltar la línea de estado. */
    i += 2;
    while (i < h->raw_len) {
        DWORD e = i;
        while (e < h->raw_len && h->raw[e] != '\r') e++;
        if (e - i > nlen && h->raw[i + nlen] == ':' && hc_ieq(h->raw + i, name, nlen)) {
            if (found++ == index) {
                DWORD v = i + nlen + 1;
                while (v < e && (h->raw[v] == ' ' || h->raw[v] == '\t')) v++;
                DWORD end = e;
                while (end > v && (h->raw[end - 1] == ' ' || h->raw[end - 1] == '\t')) end--;
                *val = h->raw + v;
                *vlen = end - v;
                return TRUE;
            }
        }
        i = e + 2;
    }
    return FALSE;
}

static BOOL hc_parse_number(const char *s, DWORD n, ULONGLONG *out) {
    if (n == 0 || n > 18) return FALSE;
    ULONGLONG v = 0;
    for (DWORD i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return FALSE;
        v = v * 10 + (ULONGLONG)(s[i] - '0');
    }
    *out = v;
    return TRUE;
}

/* Lee la línea de estado y las cabeceras. */
static DWORD hc_read_head(struct hc *h) {
    for (;;) {
        DWORD end = 0, skip = 0;
        for (DWORD i = h->bpos; i + 1 < h->blen; i++) {
            if (h->buf[i] == '\n' && h->buf[i + 1] == '\n') { end = i + 1; skip = 1; break; }
            if (h->buf[i] == '\n' && h->buf[i + 1] == '\r' && i + 2 < h->blen && h->buf[i + 2] == '\n') { end = i + 1; skip = 2; break; }
        }
        if (end != 0) {
            DWORD n = end - h->bpos;
            if (h->raw_len + n * 2 + 2 > HC_MAX_HEAD) return HC_E_INVALID_RESPONSE;
            /* Copiar con \r\n al final de cada línea. */
            char *raw = hc_alloc(n * 2 + 3);
            if (raw == NULL) return ERROR_NOT_ENOUGH_MEMORY;
            DWORD r = 0;
            for (DWORD i = h->bpos; i < end; i++) {
                char c = h->buf[i];
                if (c == '\r') continue;
                if (c == '\n') { raw[r++] = '\r'; raw[r++] = '\n'; continue; }
                if (c == 0) { hc_free(raw); return HC_E_INVALID_RESPONSE; }
                raw[r++] = c;
            }
            raw[r++] = '\r';
            raw[r++] = '\n';
            hc_free(h->raw);
            h->raw = raw;
            h->raw_len = r;
            h->bpos = end + skip;
            return 0;
        }
        if (h->blen - h->bpos >= HC_BUF - 1) {
            return HC_E_INVALID_RESPONSE;   /* Cabeceras de más de 16 KB. */
        }
        DWORD err = 0;
        int r = hc_fill(h, &err);
        if (r < 0) return err;
        if (r == 0) return h->blen > h->bpos ? HC_E_INVALID_RESPONSE : HC_E_CONNECTION;
    }
}

static DWORD hc_parse_head(struct hc *h) {
    const char *r = h->raw;
    if (h->raw_len < 14 || !hc_ieq(r, "HTTP/", 5) || r[5] < '0' || r[5] > '9' || r[6] != '.'
     || r[7] < '0' || r[7] > '9' || r[8] != ' ')
        return HC_E_INVALID_RESPONSE;
    memcpy(h->version, r, 8);
    h->version[8] = 0;
    int st = 0;
    for (int i = 9; i < 12; i++) {
        if (r[i] < '0' || r[i] > '9') return HC_E_INVALID_RESPONSE;
        st = st * 10 + (r[i] - '0');
    }
    if (st < 100 || (r[12] != ' ' && r[12] != '\r')) return HC_E_INVALID_RESPONSE;
    h->status = st;
    /* Revisar cada línea: "Nombre: valor". */
    DWORD i = 0;
    while (i < h->raw_len && r[i] != '\r') i++;
    i += 2;
    while (i < h->raw_len) {
        DWORD e = i, c = i;
        while (e < h->raw_len && r[e] != '\r') e++;
        if (e == i) break;   /* La línea vacía del final. */
        while (c < e && r[c] != ':') c++;
        if (c == e || !hc_token_ok(r + i, c - i)) return HC_E_INVALID_RESPONSE;
        i = e + 2;
    }
    const char *v;
    DWORD vl;
    BOOL chunked = FALSE;
    for (DWORD k = 0; hc_header(h, "transfer-encoding", 17, k, &v, &vl); k++)
        for (DWORD j = 0; j + 7 <= vl; j++)
            if (hc_ieq(v + j, "chunked", 7)) chunked = TRUE;
    ULONGLONG len = 0;
    BOOL has_len = FALSE;
    for (DWORD k = 0; hc_header(h, "content-length", 14, k, &v, &vl); k++) {
        ULONGLONG x;
        if (!hc_parse_number(v, vl, &x)) return HC_E_INVALID_RESPONSE;
        if (has_len && x != len) return HC_E_INVALID_RESPONSE;   /* Dos tamaños distintos: engaño. */
        len = x;
        has_len = TRUE;
    }
    if (hc_ieq(h->method, "HEAD", 5) || st < 200 || st == 204 || st == 304) h->mode = HC_NONE;
    else if (chunked) h->mode = HC_CHUNKED;
    else if (has_len) { h->mode = HC_LENGTH; h->left = len; }
    else h->mode = HC_CLOSE;
    return 0;
}

/* Siguiente dirección de una redirección; FALSE si no se sigue. */
static BOOL hc_redirect_target(struct hc *h, const char *loc, DWORD ll, BOOL *secure, char host[256], USHORT *port, char **path) {
    char *l = hc_strndup(loc, ll);
    if (l == NULL) return FALSE;
    DWORD e;
    if (hc_ieq(l, "http://", 7) || hc_ieq(l, "https://", 8)) {
        e = hc_parse_url(l, secure, host, port, path);
    } else if (l[0] == '/' && l[1] == '/') {
        char *full = hc_alloc(ll + 8);
        if (full == NULL) { hc_free(l); return FALSE; }
        memcpy(full, h->secure ? "https:" : "http:", h->secure ? 6 : 5);
        memcpy(full + (h->secure ? 6 : 5), l, ll);
        e = hc_parse_url(full, secure, host, port, path);
        hc_free(full);
    } else {
        *secure = h->secure;
        memcpy(host, h->host, 256);
        *port = h->port;
        if (l[0] == '/') {
            *path = hc_clean_path(l);
        } else {
            /* Relativa: a la carpeta de la ruta actual. */
            DWORD dir = 0;
            for (DWORD i = 0; h->path[i] && h->path[i] != '?'; i++)
                if (h->path[i] == '/') dir = i + 1;
            char *t = hc_alloc(dir + ll + 1);
            if (t == NULL) { hc_free(l); return FALSE; }
            memcpy(t, h->path, dir);
            memcpy(t + dir, l, ll);
            *path = hc_clean_path(t);
            hc_free(t);
        }
        e = *path == NULL ? HC_E_INVALID_URL : 0;
    }
    hc_free(l);
    if (e != 0) return FALSE;
    if (h->secure && !*secure) {   /* Nunca de https a http. */
        hc_free(*path);
        return FALSE;
    }
    return TRUE;
}

/* Espera la respuesta; sigue redirecciones si se puede. */
static DWORD hc_receive(struct hc *h) {
    if (!h->sent) return HC_E_BAD_STATE;
    if (h->received) return 0;
    if (h->buf == NULL && (h->buf = hc_alloc(HC_BUF)) == NULL) return ERROR_NOT_ENOUGH_MEMORY;
    for (;;) {
        if (h->written < h->total_len) return HC_E_BAD_STATE;   /* Falta cuerpo por mandar. */
        DWORD e;
        do {
            if ((e = hc_read_head(h)) != 0 || (e = hc_parse_head(h)) != 0) {
                hc_disconnect(h);
                return e;
            }
        } while (h->status >= 100 && h->status < 200);   /* 100 Continue y parecidos. */
        h->received = TRUE;
        int st = h->status;
        const char *loc;
        DWORD ll;
        if (h->no_redirect || (st != 301 && st != 302 && st != 303 && st != 307 && st != 308)
         || h->redirects >= HC_MAX_REDIRECTS || !hc_header(h, "location", 8, 0, &loc, &ll))
            return 0;
        BOOL keep_body = st == 307 || st == 308;
        BOOL to_get = st == 303 || ((st == 301 || st == 302) && hc_ieq(h->method, "POST", 5));
        if (keep_body && (h->body_partial || h->body_len != h->total_len)) return 0;   /* No se puede repetir. */
        BOOL secure;
        char host[256];
        USHORT port;
        char *path;
        if (!hc_redirect_target(h, loc, ll, &secure, host, &port, &path)) return 0;
        h->redirects++;
        hc_free(h->path);
        h->path = path;
        memcpy(h->host, host, 256);
        h->port = port;
        h->secure = secure;
        if (to_get && !hc_ieq(h->method, "HEAD", 5)) {
            memcpy(h->method, "GET", 4);
            hc_free(h->body);
            h->body = NULL;
            h->body_len = 0;
        }
        DWORD blen = to_get ? 0 : h->body_len;
        if ((e = hc_send(h, h->body, blen, blen)) != 0) return e;
    }
}

/* ---- Crear y liberar ---- */

static struct hc *hc_new(const char *method, const char *host, USHORT port, BOOL secure, const char *path, const char *agent) {
    struct hc *h = hc_alloc(sizeof(*h));
    if (h == NULL) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    h->s = INVALID_SOCKET;
    if (method == NULL || *method == 0) method = "GET";
    size_t ml = strlen(method);
    if (ml >= sizeof(h->method) || !hc_token_ok(method, (DWORD)ml) || !hc_host_ok(host)) {
        hc_free(h);
        SetLastError(ml >= sizeof(h->method) ? ERROR_INVALID_PARAMETER : HC_E_INVALID_URL);
        return NULL;
    }
    memcpy(h->method, method, ml);
    memcpy(h->host, host, strlen(host) + 1);
    h->secure = secure;
    h->port = port != 0 ? port : (secure ? 443 : 80);
    h->path = hc_clean_path(path);
    if (agent != NULL) {
        for (const char *a = agent; *a; a++)
            if ((unsigned char)*a < ' ') { agent = NULL; break; }   /* Sin saltos de línea. */
    }
    h->agent = agent != NULL ? hc_strdup(agent) : NULL;
    h->connect_ms = 60000;
    h->send_ms = 30000;
    h->recv_ms = 30000;
    if (h->path == NULL) {
        hc_free(h->agent);
        hc_free(h);
        SetLastError(HC_E_INVALID_URL);
        return NULL;
    }
    return h;
}

static void hc_destroy(struct hc *h) {
    if (h == NULL) return;
    hc_disconnect(h);
    hc_free(h->path);
    hc_free(h->agent);
    hc_free(h->extra);
    hc_free(h->body);
    hc_free(h->raw);
    hc_free(h->buf);
    hc_free(h);
}

/* ---- Preguntas sobre la respuesta (QueryHeaders / HttpQueryInfo) ---- */

#define HC_Q_FLAG_REQUEST  0x80000000
#define HC_Q_FLAG_SYSTIME  0x40000000
#define HC_Q_FLAG_NUMBER   0x20000000
#define HC_Q_FLAG_NUMBER64 0x08000000
#define HC_Q_CUSTOM        65535

static const struct { WORD id; const char *name; } hc_qnames[] = {
    { 0, "mime-version" }, { 1, "content-type" }, { 2, "content-transfer-encoding" }, { 3, "content-id" },
    { 4, "content-description" }, { 5, "content-length" }, { 6, "content-language" }, { 7, "allow" },
    { 8, "public" }, { 9, "date" }, { 10, "expires" }, { 11, "last-modified" }, { 13, "uri" },
    { 17, "cost" }, { 23, "connection" }, { 24, "accept" }, { 25, "accept-charset" },
    { 26, "accept-encoding" }, { 27, "authorization" }, { 29, "content-encoding" }, { 31, "forwarded" },
    { 32, "from" }, { 33, "location" }, { 34, "orig-uri" }, { 35, "referer" }, { 36, "retry-after" },
    { 37, "server" }, { 38, "title" }, { 39, "user-agent" }, { 40, "www-authenticate" },
    { 41, "proxy-authenticate" }, { 42, "accept-ranges" }, { 43, "set-cookie" }, { 44, "cookie" },
    { 46, "refresh" }, { 47, "content-disposition" }, { 48, "age" }, { 49, "cache-control" },
    { 50, "content-base" }, { 51, "content-location" }, { 52, "content-md5" }, { 53, "content-range" },
    { 54, "etag" }, { 55, "host" }, { 56, "if-match" }, { 57, "if-modified-since" }, { 58, "if-none-match" },
    { 59, "if-range" }, { 60, "if-unmodified-since" }, { 61, "max-forwards" }, { 62, "proxy-authorization" },
    { 63, "transfer-encoding" }, { 64, "upgrade" }, { 65, "vary" }, { 66, "via" }, { 67, "warning" },
    { 68, "expect" }, { 69, "proxy-connection" }, { 70, "unless-modified-since" },
};

/* Pone texto (bytes de 8 bits) en el búfer del programa, en char o WCHAR. */
static BOOL hc_out_text(const char *s, DWORD n, void *buf, DWORD *len, BOOL wide) {
    DWORD cs = wide ? 2 : 1;
    DWORD need = (n + 1) * cs;
    if (buf == NULL || *len < need) {
        *len = need;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    for (DWORD i = 0; i < n; i++) {
        if (wide) ((WCHAR *)buf)[i] = (WCHAR)(unsigned char)s[i];
        else ((char *)buf)[i] = s[i];
    }
    if (wide) ((WCHAR *)buf)[n] = 0; else ((char *)buf)[n] = 0;
    *len = n * cs;
    return TRUE;
}

/* name: para HC_Q_CUSTOM (ya en 8 bits). */
static BOOL hc_query(struct hc *h, DWORD level, const char *name, void *buf, DWORD *len, DWORD *index, BOOL wide) {
    if (len == NULL) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (!h->received) { SetLastError(HC_E_BAD_STATE); return FALSE; }
    DWORD id = level & 0xFFFF;
    DWORD idx = index != NULL ? *index : 0;
    if (level & (HC_Q_FLAG_REQUEST | HC_Q_FLAG_SYSTIME)) { SetLastError(HC_E_HEADER_NOT_FOUND); return FALSE; }
    const char *v = NULL;
    DWORD vl = 0;
    char *tmp = NULL;
    BOOL single = TRUE;
    if (id == 18) { v = h->version; vl = (DWORD)strlen(h->version); }
    else if (id == 19) { v = h->raw + 9; vl = 3; }
    else if (id == 20) {
        DWORD e = 9;
        while (e < h->raw_len && h->raw[e] != '\r') e++;
        v = h->raw + (e > 13 ? 13 : e);
        vl = e > 13 ? e - 13 : 0;
    } else if (id == 21 || id == 22) {
        if (id == 22) { v = h->raw; vl = h->raw_len; }
        else {
            tmp = hc_alloc(h->raw_len + 2);
            if (tmp == NULL) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
            DWORD j = 0;
            for (DWORD i = 0; i < h->raw_len; i++) {
                if (h->raw[i] == '\r') continue;
                tmp[j++] = h->raw[i] == '\n' ? 0 : h->raw[i];
            }
            tmp[j++] = 0;
            v = tmp;
            vl = j;
        }
    } else {
        single = FALSE;
        const char *n = NULL;
        if (id == HC_Q_CUSTOM) n = name;
        else
            for (unsigned i = 0; i < sizeof(hc_qnames) / sizeof(hc_qnames[0]); i++)
                if (hc_qnames[i].id == id) n = hc_qnames[i].name;
        if (n == NULL || !hc_header(h, n, (DWORD)strlen(n), idx, &v, &vl)) {
            SetLastError(HC_E_HEADER_NOT_FOUND);
            return FALSE;
        }
    }
    if (single && idx > 0) { hc_free(tmp); SetLastError(HC_E_HEADER_NOT_FOUND); return FALSE; }
    BOOL ok;
    if (level & (HC_Q_FLAG_NUMBER | HC_Q_FLAG_NUMBER64)) {
        DWORD sz = (level & HC_Q_FLAG_NUMBER64) ? 8 : 4;
        ULONGLONG x;
        if (!hc_parse_number(v, vl, &x)) { hc_free(tmp); SetLastError(ERROR_INVALID_DATA); return FALSE; }
        if (buf == NULL || *len < sz) { *len = sz; hc_free(tmp); SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
        if (sz == 8) *(ULONGLONG *)buf = x; else *(DWORD *)buf = (DWORD)x;
        *len = sz;
        ok = TRUE;
    } else {
        ok = hc_out_text(v, vl, buf, len, wide);
    }
    hc_free(tmp);
    if (ok && index != NULL) *index = idx + 1;
    return ok;
}

/* ---- Partir direcciones (CrackUrl) ---- */

/* Igual en memoria que URL_COMPONENTSA/W. */
struct hc_urlc {
    DWORD size;
    void *scheme; DWORD scheme_len; int nscheme;
    void *host; DWORD host_len; WORD port;
    void *user; DWORD user_len;
    void *pass; DWORD pass_len;
    void *path; DWORD path_len;
    void *extra; DWORD extra_len;
};

static unsigned hc_ch(const void *s, DWORD i, BOOL wide) {
    return wide ? ((const WCHAR *)s)[i] : ((const unsigned char *)s)[i];
}

static BOOL hc_part(const void *url, DWORD start, DWORD n, void **dst, DWORD *dlen, BOOL wide) {
    DWORD cs = wide ? 2 : 1;
    if (*dst != NULL && *dlen > 0) {
        if (*dlen <= n) {
            *dlen = n + 1;
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        memcpy(*dst, (const char *)url + start * cs, n * cs);
        memset((char *)*dst + n * cs, 0, cs);
        *dlen = n;
    } else if (*dlen != 0) {
        *dst = (char *)url + start * cs;
        *dlen = n;
    }
    return TRUE;
}

/* Esquemas: http/https tienen número distinto en WinHTTP (1, 2) y WinINet (3, 4). */
static BOOL hc_crack(const void *url, DWORD len, struct hc_urlc *uc, BOOL wide, int n_http, int n_https, BOOL need_known) {
    if (url == NULL || uc == NULL || uc->size < sizeof(*uc)) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (len == 0) while (hc_ch(url, len, wide) != 0) len++;
    DWORD i = 0;
    while (i < len && hc_ch(url, i, wide) != ':') {
        unsigned c = hc_ch(url, i, wide);
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.'))
            break;
        i++;
    }
    if (i == 0 || i >= len || hc_ch(url, i, wide) != ':') { SetLastError(HC_E_INVALID_URL); return FALSE; }
    char sch[8] = {0};
    for (DWORD k = 0; k < i && k < 7; k++) sch[k] = hc_lower((char)hc_ch(url, k, wide));
    int nscheme = -1;
    WORD port = 0;
    if (i == 4 && hc_ieq(sch, "http", 4)) { nscheme = n_http; port = 80; }
    else if (i == 5 && hc_ieq(sch, "https", 5)) { nscheme = n_https; port = 443; }
    else if (need_known) { SetLastError(HC_E_BAD_SCHEME); return FALSE; }
    DWORD scheme_len = i;
    i++;
    DWORD hs = i, hl = 0, us = i, ul = 0, ps = i, pl = 0;
    if (i + 1 < len && hc_ch(url, i, wide) == '/' && hc_ch(url, i + 1, wide) == '/') {
        i += 2;
        DWORD a = i, e = i;
        while (e < len && hc_ch(url, e, wide) != '/' && hc_ch(url, e, wide) != '?' && hc_ch(url, e, wide) != '#') e++;
        DWORD at = e;
        for (DWORD k = a; k < e; k++) if (hc_ch(url, k, wide) == '@') at = k;
        if (at < e) {
            DWORD c = a;
            while (c < at && hc_ch(url, c, wide) != ':') c++;
            us = a; ul = c - a;
            if (c < at) { ps = c + 1; pl = at - c - 1; }
            a = at + 1;
        }
        DWORD c = a;
        while (c < e && hc_ch(url, c, wide) != ':') c++;
        hs = a; hl = c - a;
        if (c < e) {
            DWORD v = 0;
            if (c + 1 == e) { SetLastError(HC_E_INVALID_URL); return FALSE; }
            for (DWORD k = c + 1; k < e; k++) {
                unsigned d = hc_ch(url, k, wide);
                if (d < '0' || d > '9' || v > 65535) { SetLastError(HC_E_INVALID_URL); return FALSE; }
                v = v * 10 + (d - '0');
            }
            if (v > 65535) { SetLastError(HC_E_INVALID_URL); return FALSE; }
            port = (WORD)v;
        }
        i = e;
    }
    DWORD pa = i;
    while (i < len && hc_ch(url, i, wide) != '?' && hc_ch(url, i, wide) != '#') i++;
    DWORD path_len = i - pa;
    uc->nscheme = nscheme;
    uc->port = port;
    return hc_part(url, 0, scheme_len, &uc->scheme, &uc->scheme_len, wide)
        && hc_part(url, hs, hl, &uc->host, &uc->host_len, wide)
        && hc_part(url, us, ul, &uc->user, &uc->user_len, wide)
        && hc_part(url, ps, pl, &uc->pass, &uc->pass_len, wide)
        && hc_part(url, pa, path_len, &uc->path, &uc->path_len, wide)
        && hc_part(url, i, len - i, &uc->extra, &uc->extra_len, wide);
}

/* ---- Asas (HINTERNET) ---- */

enum { HK_SESSION = 1, HK_CONNECT = 2, HK_REQUEST = 4 };

struct hobj {
    int kind;
    char *agent;
    DWORD connect_ms, send_ms, recv_ms;
    BOOL no_redirect;
    char host[256];
    USHORT port;
    struct hc *req;
};

#define HC_MAX_HANDLES 512
static struct hobj *hc_handles[HC_MAX_HANDLES];
static CRITICAL_SECTION hc_lock;

static void *hc_handle_new(int kind) {
    struct hobj *o = hc_alloc(sizeof(*o));
    if (o == NULL) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    o->kind = kind;
    o->connect_ms = 60000;
    o->send_ms = 30000;
    o->recv_ms = 30000;
    EnterCriticalSection(&hc_lock);
    for (int i = 0; i < HC_MAX_HANDLES; i++) {
        if (hc_handles[i] == NULL) {
            hc_handles[i] = o;
            LeaveCriticalSection(&hc_lock);
            return o;
        }
    }
    LeaveCriticalSection(&hc_lock);
    hc_free(o);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return NULL;
}

/* La asa, si es nuestra y de la clase pedida. */
static struct hobj *hc_handle_get(void *h, int kinds) {
    struct hobj *found = NULL;
    if (h == NULL) { SetLastError(ERROR_INVALID_HANDLE); return NULL; }
    EnterCriticalSection(&hc_lock);
    for (int i = 0; i < HC_MAX_HANDLES; i++)
        if (hc_handles[i] == h) found = h;
    LeaveCriticalSection(&hc_lock);
    if (found == NULL) { SetLastError(ERROR_INVALID_HANDLE); return NULL; }
    if (!(found->kind & kinds)) { SetLastError(HC_E_INCORRECT_HANDLE); return NULL; }
    return found;
}

static BOOL hc_handle_close(void *h) {
    struct hobj *o = NULL;
    EnterCriticalSection(&hc_lock);
    for (int i = 0; i < HC_MAX_HANDLES; i++) {
        if (h != NULL && hc_handles[i] == h) {
            o = h;
            hc_handles[i] = NULL;
        }
    }
    LeaveCriticalSection(&hc_lock);
    if (o == NULL) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    hc_destroy(o->req);
    hc_free(o->agent);
    hc_free(o);
    return TRUE;
}

/* Una asa hija copia lo de su madre (así no depende de que siga abierta). */
static void hc_inherit(struct hobj *child, const struct hobj *parent) {
    child->agent = parent->agent != NULL ? hc_strdup(parent->agent) : NULL;
    child->connect_ms = parent->connect_ms;
    child->send_ms = parent->send_ms;
    child->recv_ms = parent->recv_ms;
    child->no_redirect = parent->no_redirect;
    memcpy(child->host, parent->host, sizeof(child->host));
    child->port = parent->port;
}

static void hc_apply_timeouts(struct hobj *o) {
    if (o->req != NULL) {
        o->req->connect_ms = o->connect_ms;
        o->req->send_ms = o->send_ms;
        o->req->recv_ms = o->recv_ms;
        o->req->no_redirect = o->no_redirect;
    }
}

/* Banderas de "ignorar errores del certificado" (iguales en las dos DLL). */
#define HC_SECURITY_FLAGS_OPTION 31
#define HC_IGNORE_CERT_FLAGS (0x00000080 | 0x00000100 | 0x00000200 | 0x00001000 | 0x00002000)

static BOOL hc_set_dword(DWORD *dst, const void *buf, DWORD len) {
    if (buf == NULL || len < sizeof(DWORD)) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    *dst = *(const DWORD *)buf;
    return TRUE;
}

static BOOL hc_set_error(DWORD e) {
    SetLastError(e);
    return FALSE;
}

static BOOL hc_init(void) {
    InitializeCriticalSection(&hc_lock);
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
}

#endif
