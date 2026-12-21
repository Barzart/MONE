/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* wininet.dll de MONE: la otra forma en que los programas de Windows bajan
 * páginas (InternetOpenUrl, InternetReadFile...). El trabajo lo hace
 * httpcore.h, igual que en winhttp.dll.
 *
 * Solo HTTP y HTTPS (FTP no), solo síncrono, sin proxy, sin caché y sin
 * cookies guardadas. La revisión del certificado no se puede apagar:
 * INTERNET_FLAG_IGNORE_CERT_* no hace nada y SECURITY_FLAG_IGNORE_* se
 * niega. */
#include "httpcore.h"
#undef DECLSPEC_IMPORT
#define DECLSPEC_IMPORT
#include <wininet.h>

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) return hc_init();
    return TRUE;
}

static BOOL fail(DWORD e) { return hc_set_error(e); }

/* Texto del programa en char (A) o WCHAR (W) -> UTF-8 (A se toma tal cual). */
static char *in_text(const void *s, int len, BOOL wide) {
    if (s == NULL) return NULL;
    if (wide) return hc_wtoa(s, len);
    if (len < 0) return hc_strdup(s);
    return hc_strndup(s, (DWORD)len);
}

/* ---- Sesión y conexión ---- */

static HINTERNET open_session(const void *agent, DWORD flags, BOOL wide) {
    if (flags & INTERNET_FLAG_ASYNC) {
        SetLastError(ERROR_NOT_SUPPORTED);
        return NULL;
    }
    struct hobj *o = hc_handle_new(HK_SESSION);
    if (o == NULL) return NULL;
    o->agent = in_text(agent, -1, wide);
    SetLastError(0);
    return o;
}

HINTERNET WINAPI InternetOpenA(LPCSTR agent, DWORD access, LPCSTR proxy, LPCSTR bypass, DWORD flags) {
    (void)access; (void)proxy; (void)bypass;
    return open_session(agent, flags, FALSE);
}

HINTERNET WINAPI InternetOpenW(LPCWSTR agent, DWORD access, LPCWSTR proxy, LPCWSTR bypass, DWORD flags) {
    (void)access; (void)proxy; (void)bypass;
    return open_session(agent, flags, TRUE);
}

static HINTERNET connect_to(HINTERNET session, const void *server, INTERNET_PORT port, DWORD service, BOOL wide) {
    struct hobj *s = hc_handle_get(session, HK_SESSION);
    if (s == NULL) return NULL;
    if (service != INTERNET_SERVICE_HTTP) {
        SetLastError(ERROR_NOT_SUPPORTED);   /* FTP y gopher: no. */
        return NULL;
    }
    char *host = in_text(server, -1, wide);
    if (host == NULL || strlen(host) >= 256 || !hc_host_ok(host)) {
        hc_free(host);
        SetLastError(ERROR_INTERNET_INVALID_URL);
        return NULL;
    }
    struct hobj *o = hc_handle_new(HK_CONNECT);
    if (o != NULL) {
        hc_inherit(o, s);
        memcpy(o->host, host, strlen(host) + 1);
        o->port = port;
        SetLastError(0);
    }
    hc_free(host);
    return o;
}

HINTERNET WINAPI InternetConnectA(HINTERNET session, LPCSTR server, INTERNET_PORT port, LPCSTR user, LPCSTR pass,
                                  DWORD service, DWORD flags, DWORD_PTR ctx) {
    (void)user; (void)pass; (void)flags; (void)ctx;
    return connect_to(session, server, port, service, FALSE);
}

HINTERNET WINAPI InternetConnectW(HINTERNET session, LPCWSTR server, INTERNET_PORT port, LPCWSTR user, LPCWSTR pass,
                                  DWORD service, DWORD flags, DWORD_PTR ctx) {
    (void)user; (void)pass; (void)flags; (void)ctx;
    return connect_to(session, server, port, service, TRUE);
}

/* ---- Peticiones ---- */

static BOOL add_headers(struct hc *h, const void *headers, DWORD len, DWORD mods, BOOL wide) {
    if (headers == NULL || len == 0) return TRUE;
    char *a = in_text(headers, len == (DWORD)-1 ? -1 : (int)len, wide);
    if (a == NULL) return fail(ERROR_NOT_ENOUGH_MEMORY);
    BOOL ok = hc_add_headers(h, a, (DWORD)strlen(a), mods);
    hc_free(a);
    return ok;
}

static struct hobj *new_request(struct hobj *parent, struct hc *h, DWORD flags) {
    struct hobj *o = hc_handle_new(HK_REQUEST);
    if (o == NULL) {
        hc_destroy(h);
        return NULL;
    }
    hc_inherit(o, parent);
    if (flags & INTERNET_FLAG_NO_AUTO_REDIRECT) o->no_redirect = TRUE;
    o->req = h;
    hc_apply_timeouts(o);
    return o;
}

static HINTERNET open_request(HINTERNET connect, const void *verb, const void *object, const void *referrer,
                              const void *const *accept, DWORD flags, BOOL wide) {
    struct hobj *c = hc_handle_get(connect, HK_CONNECT);
    if (c == NULL) return NULL;
    char *method = in_text(verb, -1, wide), *path = in_text(object, -1, wide);
    struct hc *h = hc_new(method, c->host, c->port, (flags & INTERNET_FLAG_SECURE) != 0, path, c->agent);
    hc_free(method);
    hc_free(path);
    if (h == NULL) return NULL;
    struct hobj *o = new_request(c, h, flags);
    if (o == NULL) return NULL;
    char *r = in_text(referrer, -1, wide);
    if (r != NULL && r[0] && strlen(r) < 2000) {
        char line[2100];
        size_t n = strlen(r);
        memcpy(line, "Referer: ", 9);
        memcpy(line + 9, r, n);
        hc_add_headers(h, line, (DWORD)(9 + n), HC_ADD);
    }
    hc_free(r);
    for (int i = 0; accept != NULL && accept[i] != NULL && i < 32; i++) {
        char *a = in_text(accept[i], -1, wide);
        if (a != NULL && strlen(a) < 280) {
            char line[300];
            size_t n = strlen(a);
            memcpy(line, "Accept: ", 8);
            memcpy(line + 8, a, n);
            hc_add_headers(h, line, (DWORD)(8 + n), HC_ADD);
        }
        hc_free(a);
    }
    SetLastError(0);
    return o;
}

HINTERNET WINAPI HttpOpenRequestA(HINTERNET connect, LPCSTR verb, LPCSTR object, LPCSTR version, LPCSTR referrer,
                                  LPCSTR *accept, DWORD flags, DWORD_PTR ctx) {
    (void)version; (void)ctx;
    return open_request(connect, verb, object, referrer, (const void *const *)accept, flags, FALSE);
}

HINTERNET WINAPI HttpOpenRequestW(HINTERNET connect, LPCWSTR verb, LPCWSTR object, LPCWSTR version, LPCWSTR referrer,
                                  LPCWSTR *accept, DWORD flags, DWORD_PTR ctx) {
    (void)version; (void)ctx;
    return open_request(connect, verb, object, referrer, (const void *const *)accept, flags, TRUE);
}

BOOL WINAPI HttpAddRequestHeadersA(HINTERNET request, LPCSTR headers, DWORD len, DWORD mods) {
    struct hobj *o = hc_handle_get(request, HK_REQUEST);
    return o != NULL && add_headers(o->req, headers, len, mods, FALSE);
}

BOOL WINAPI HttpAddRequestHeadersW(HINTERNET request, LPCWSTR headers, DWORD len, DWORD mods) {
    struct hobj *o = hc_handle_get(request, HK_REQUEST);
    return o != NULL && add_headers(o->req, headers, len, mods, TRUE);
}

/* WinINet manda la petición y espera la respuesta en una sola llamada. */
static BOOL send_request(HINTERNET request, const void *headers, DWORD len, LPVOID opt, DWORD optlen, BOOL wide) {
    struct hobj *o = hc_handle_get(request, HK_REQUEST);
    if (o == NULL) return FALSE;
    if (!add_headers(o->req, headers, len, HC_ADD, wide)) return FALSE;
    if (opt == NULL) optlen = 0;
    hc_apply_timeouts(o);
    o->req->redirects = 0;
    DWORD e = hc_send(o->req, opt, optlen, optlen);
    if (e == 0) e = hc_receive(o->req);
    if (e != 0) return fail(e);
    SetLastError(0);
    return TRUE;
}

BOOL WINAPI HttpSendRequestA(HINTERNET request, LPCSTR headers, DWORD len, LPVOID opt, DWORD optlen) {
    return send_request(request, headers, len, opt, optlen, FALSE);
}

BOOL WINAPI HttpSendRequestW(HINTERNET request, LPCWSTR headers, DWORD len, LPVOID opt, DWORD optlen) {
    return send_request(request, headers, len, opt, optlen, TRUE);
}

static HINTERNET open_url(HINTERNET session, const void *url, const void *headers, DWORD len, DWORD flags, BOOL wide) {
    struct hobj *s = hc_handle_get(session, HK_SESSION);
    if (s == NULL) return NULL;
    char *u = in_text(url, -1, wide);
    if (u == NULL) {
        SetLastError(url == NULL ? ERROR_INVALID_PARAMETER : ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    BOOL secure;
    char host[256];
    USHORT port;
    char *path = NULL;
    DWORD e = hc_parse_url(u, &secure, host, &port, &path);
    hc_free(u);
    if (e != 0) {
        SetLastError(e == HC_E_BAD_SCHEME ? ERROR_INTERNET_UNRECOGNIZED_SCHEME : e);
        return NULL;
    }
    struct hc *h = hc_new("GET", host, port, secure, path, s->agent);
    hc_free(path);
    if (h == NULL) return NULL;
    struct hobj *o = new_request(s, h, flags);
    if (o == NULL) return NULL;
    if (!send_request(o, headers, len, NULL, 0, wide)) {
        DWORD err = GetLastError();
        hc_handle_close(o);
        SetLastError(err);
        return NULL;
    }
    return o;
}

HINTERNET WINAPI InternetOpenUrlA(HINTERNET session, LPCSTR url, LPCSTR headers, DWORD len, DWORD flags, DWORD_PTR ctx) {
    (void)ctx;
    return open_url(session, url, headers, len, flags, FALSE);
}

HINTERNET WINAPI InternetOpenUrlW(HINTERNET session, LPCWSTR url, LPCWSTR headers, DWORD len, DWORD flags, DWORD_PTR ctx) {
    (void)ctx;
    return open_url(session, url, headers, len, flags, TRUE);
}

/* ---- Respuesta ---- */

static BOOL query_info(HINTERNET request, DWORD level, LPVOID buf, LPDWORD len, LPDWORD index, BOOL wide) {
    struct hobj *o = hc_handle_get(request, HK_REQUEST);
    if (o == NULL) return FALSE;
    char *name = NULL;
    if ((level & 0xFFFF) == HC_Q_CUSTOM) {
        /* En WinINet el nombre viene dentro del mismo búfer. */
        if (buf == NULL || len == NULL) return fail(ERROR_INVALID_PARAMETER);
        DWORD max = *len / (wide ? 2 : 1), n = 0;
        while (n < max && (wide ? ((WCHAR *)buf)[n] : ((char *)buf)[n]) != 0) n++;
        if (n == max) return fail(ERROR_INVALID_PARAMETER);
        name = in_text(buf, (int)n, wide);
        if (name == NULL || !hc_token_ok(name, (DWORD)strlen(name))) {
            hc_free(name);
            return fail(ERROR_HTTP_HEADER_NOT_FOUND);
        }
    }
    BOOL ok = hc_query(o->req, level, name, buf, len, index, wide);
    hc_free(name);
    return ok;
}

BOOL WINAPI HttpQueryInfoA(HINTERNET request, DWORD level, LPVOID buf, LPDWORD len, LPDWORD index) {
    return query_info(request, level, buf, len, index, FALSE);
}

BOOL WINAPI HttpQueryInfoW(HINTERNET request, DWORD level, LPVOID buf, LPDWORD len, LPDWORD index) {
    return query_info(request, level, buf, len, index, TRUE);
}

BOOL WINAPI InternetQueryDataAvailable(HINTERNET h, LPDWORD avail, DWORD flags, DWORD_PTR ctx) {
    (void)flags; (void)ctx;
    struct hobj *o = hc_handle_get(h, HK_REQUEST);
    if (o == NULL) return FALSE;
    DWORD n = 0, e = hc_available(o->req, &n);
    if (e != 0) return fail(e);
    if (avail != NULL) *avail = n;
    return TRUE;
}

/* InternetReadFile llena el búfer entero (o hasta el final), como Windows. */
BOOL WINAPI InternetReadFile(HINTERNET h, LPVOID buf, DWORD n, LPDWORD read) {
    struct hobj *o = hc_handle_get(h, HK_REQUEST);
    if (o == NULL) return FALSE;
    if (read == NULL || (buf == NULL && n > 0)) return fail(ERROR_INVALID_PARAMETER);
    DWORD total = 0;
    while (total < n) {
        DWORD got = 0, e = hc_read(o->req, (char *)buf + total, n - total, &got);
        if (e != 0) {
            *read = total;
            return total > 0 ? TRUE : fail(e);
        }
        if (got == 0) break;
        total += got;
    }
    *read = total;
    return TRUE;
}

BOOL WINAPI InternetCloseHandle(HINTERNET h) { return hc_handle_close(h); }

/* ---- Opciones ---- */

static BOOL set_option(HINTERNET h, DWORD option, LPVOID buf, DWORD len) {
    if (h == NULL) return TRUE;   /* Opciones globales: se aceptan sin cambiar nada. */
    struct hobj *o = hc_handle_get(h, HK_SESSION | HK_CONNECT | HK_REQUEST);
    if (o == NULL) return FALSE;
    DWORD v = 0;
    switch (option) {
    case INTERNET_OPTION_SECURITY_FLAGS:
        if (!hc_set_dword(&v, buf, len)) return FALSE;
        if (v & HC_IGNORE_CERT_FLAGS) return fail(ERROR_ACCESS_DENIED);   /* La revisión no se apaga. */
        return TRUE;
    case INTERNET_OPTION_CONNECT_TIMEOUT:
        if (!hc_set_dword(&o->connect_ms, buf, len)) return FALSE;
        break;
    case INTERNET_OPTION_SEND_TIMEOUT:
        if (!hc_set_dword(&o->send_ms, buf, len)) return FALSE;
        break;
    case INTERNET_OPTION_RECEIVE_TIMEOUT:
        if (!hc_set_dword(&o->recv_ms, buf, len)) return FALSE;
        break;
    default:
        return TRUE;
    }
    hc_apply_timeouts(o);
    return TRUE;
}

BOOL WINAPI InternetSetOptionA(HINTERNET h, DWORD option, LPVOID buf, DWORD len) { return set_option(h, option, buf, len); }
BOOL WINAPI InternetSetOptionW(HINTERNET h, DWORD option, LPVOID buf, DWORD len) { return set_option(h, option, buf, len); }

static BOOL query_option(HINTERNET h, DWORD option, LPVOID buf, LPDWORD len) {
    if (len == NULL) return fail(ERROR_INVALID_PARAMETER);
    struct hobj *o = hc_handle_get(h, HK_SESSION | HK_CONNECT | HK_REQUEST);
    if (o == NULL) return FALSE;
    DWORD v;
    switch (option) {
    case INTERNET_OPTION_SECURITY_FLAGS: v = o->req != NULL && o->req->secure ? SECURITY_FLAG_SECURE : 0; break;
    case INTERNET_OPTION_CONNECT_TIMEOUT: v = o->connect_ms; break;
    case INTERNET_OPTION_SEND_TIMEOUT: v = o->send_ms; break;
    case INTERNET_OPTION_RECEIVE_TIMEOUT: v = o->recv_ms; break;
    case INTERNET_OPTION_HANDLE_TYPE:
        v = o->kind == HK_SESSION ? INTERNET_HANDLE_TYPE_INTERNET
          : o->kind == HK_CONNECT ? INTERNET_HANDLE_TYPE_CONNECT_HTTP : INTERNET_HANDLE_TYPE_HTTP_REQUEST;
        break;
    default:
        return fail(ERROR_INTERNET_INVALID_OPTION);
    }
    if (buf == NULL || *len < sizeof(DWORD)) {
        *len = sizeof(DWORD);
        return fail(ERROR_INSUFFICIENT_BUFFER);
    }
    *(DWORD *)buf = v;
    *len = sizeof(DWORD);
    return TRUE;
}

BOOL WINAPI InternetQueryOptionA(HINTERNET h, DWORD option, LPVOID buf, LPDWORD len) { return query_option(h, option, buf, len); }
BOOL WINAPI InternetQueryOptionW(HINTERNET h, DWORD option, LPVOID buf, LPDWORD len) { return query_option(h, option, buf, len); }

/* ---- Otras ---- */

BOOL WINAPI InternetCrackUrlA(LPCSTR url, DWORD len, DWORD flags, LPURL_COMPONENTSA uc) {
    (void)flags;
    return hc_crack(url, len, (struct hc_urlc *)uc, FALSE, INTERNET_SCHEME_HTTP, INTERNET_SCHEME_HTTPS, FALSE);
}

BOOL WINAPI InternetCrackUrlW(LPCWSTR url, DWORD len, DWORD flags, LPURL_COMPONENTSW uc) {
    (void)flags;
    return hc_crack(url, len, (struct hc_urlc *)uc, TRUE, INTERNET_SCHEME_HTTP, INTERNET_SCHEME_HTTPS, FALSE);
}

BOOL WINAPI InternetGetConnectedState(LPDWORD flags, DWORD reserved) {
    (void)reserved;
    if (flags != NULL) *flags = INTERNET_CONNECTION_LAN;
    return TRUE;
}

BOOL WINAPI InternetCheckConnectionA(LPCSTR url, DWORD flags, DWORD reserved) {
    (void)url; (void)flags; (void)reserved;
    return TRUE;
}

BOOL WINAPI InternetCheckConnectionW(LPCWSTR url, DWORD flags, DWORD reserved) {
    (void)url; (void)flags; (void)reserved;
    return TRUE;
}

DWORD WINAPI InternetAttemptConnect(DWORD reserved) {
    (void)reserved;
    return ERROR_SUCCESS;
}

INTERNET_STATUS_CALLBACK WINAPI InternetSetStatusCallbackA(HINTERNET h, INTERNET_STATUS_CALLBACK cb) {
    (void)h; (void)cb;
    return NULL;
}

INTERNET_STATUS_CALLBACK WINAPI InternetSetStatusCallbackW(HINTERNET h, INTERNET_STATUS_CALLBACK cb) {
    (void)h; (void)cb;
    return NULL;
}
