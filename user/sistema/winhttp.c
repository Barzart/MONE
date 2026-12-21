/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* winhttp.dll de MONE: para que los programas de Windows bajen páginas por
 * HTTP y HTTPS. El trabajo lo hace httpcore.h; aquí está la cara WinHTTP.
 *
 * Solo el modo de espera (síncrono): WINHTTP_FLAG_ASYNC todavía no.
 * Sin proxy (se va directo). La revisión del certificado no se puede
 * apagar: WINHTTP_OPTION_SECURITY_FLAGS con "ignorar" se niega. */
#define _WINHTTP_INTERNAL_
#include "httpcore.h"
#include <winhttp.h>

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) return hc_init();
    return TRUE;
}

static BOOL fail(DWORD e) { return hc_set_error(e); }

HINTERNET WINAPI WinHttpOpen(LPCWSTR agent, DWORD access, LPCWSTR proxy, LPCWSTR bypass, DWORD flags) {
    (void)access; (void)proxy; (void)bypass;
    if (flags & WINHTTP_FLAG_ASYNC) {
        SetLastError(ERROR_NOT_SUPPORTED);
        return NULL;
    }
    struct hobj *o = hc_handle_new(HK_SESSION);
    if (o == NULL) return NULL;
    o->agent = hc_wtoa(agent, -1);
    SetLastError(0);
    return o;
}

HINTERNET WINAPI WinHttpConnect(HINTERNET session, LPCWSTR server, INTERNET_PORT port, DWORD reserved) {
    (void)reserved;
    struct hobj *s = hc_handle_get(session, HK_SESSION);
    if (s == NULL) return NULL;
    char *host = hc_wtoa(server, -1);
    if (host == NULL || strlen(host) >= 256 || !hc_host_ok(host)) {
        hc_free(host);
        SetLastError(HC_E_INVALID_URL);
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

HINTERNET WINAPI WinHttpOpenRequest(HINTERNET connect, LPCWSTR verb, LPCWSTR object, LPCWSTR version,
                                    LPCWSTR referrer, LPCWSTR *accept, DWORD flags) {
    (void)version;
    struct hobj *c = hc_handle_get(connect, HK_CONNECT);
    if (c == NULL) return NULL;
    char *method = hc_wtoa(verb, -1), *path = hc_wtoa(object, -1);
    if ((verb != NULL && method == NULL) || (object != NULL && path == NULL)) {
        hc_free(method);
        hc_free(path);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    struct hc *h = hc_new(method, c->host, c->port, (flags & WINHTTP_FLAG_SECURE) != 0, path, c->agent);
    hc_free(method);
    hc_free(path);
    if (h == NULL) return NULL;
    struct hobj *o = hc_handle_new(HK_REQUEST);
    if (o == NULL) {
        hc_destroy(h);
        return NULL;
    }
    hc_inherit(o, c);
    o->req = h;
    hc_apply_timeouts(o);
    if (referrer != NULL && referrer[0]) {
        char *r = hc_wtoa(referrer, -1);
        if (r != NULL) {
            char line[2100];
            size_t n = strlen(r);
            if (n < 2000) {
                memcpy(line, "Referer: ", 9);
                memcpy(line + 9, r, n);
                hc_add_headers(h, line, (DWORD)(9 + n), HC_ADD);
            }
            hc_free(r);
        }
    }
    if (accept != NULL) {
        for (int i = 0; accept[i] != NULL && i < 32; i++) {
            char *a = hc_wtoa(accept[i], -1);
            if (a != NULL) {
                char line[300];
                size_t n = strlen(a);
                if (n < 280) {
                    memcpy(line, "Accept: ", 8);
                    memcpy(line + 8, a, n);
                    hc_add_headers(h, line, (DWORD)(8 + n), HC_ADD);
                }
                hc_free(a);
            }
        }
    }
    SetLastError(0);
    return o;
}

static BOOL add_headers_w(struct hc *h, LPCWSTR headers, DWORD len, DWORD mods) {
    if (headers == NULL || len == 0) return TRUE;
    char *a = hc_wtoa(headers, len == (DWORD)-1 ? -1 : (int)len);
    if (a == NULL) return fail(ERROR_NOT_ENOUGH_MEMORY);
    BOOL ok = hc_add_headers(h, a, (DWORD)strlen(a), mods);
    hc_free(a);
    return ok;
}

BOOL WINAPI WinHttpAddRequestHeaders(HINTERNET request, LPCWSTR headers, DWORD len, DWORD mods) {
    struct hobj *o = hc_handle_get(request, HK_REQUEST);
    if (o == NULL) return FALSE;
    return add_headers_w(o->req, headers, len, mods);
}

BOOL WINAPI WinHttpSendRequest(HINTERNET request, LPCWSTR headers, DWORD len, LPVOID optional, DWORD optlen,
                               DWORD total, DWORD_PTR context) {
    (void)context;
    struct hobj *o = hc_handle_get(request, HK_REQUEST);
    if (o == NULL) return FALSE;
    if (!add_headers_w(o->req, headers, len, HC_ADD)) return FALSE;
    if (optional == NULL) optlen = 0;
    hc_apply_timeouts(o);
    o->req->redirects = 0;
    DWORD e = hc_send(o->req, optional, optlen, total);
    if (e != 0) return fail(e);
    SetLastError(0);
    return TRUE;
}

BOOL WINAPI WinHttpWriteData(HINTERNET request, LPCVOID buf, DWORD n, LPDWORD written) {
    struct hobj *o = hc_handle_get(request, HK_REQUEST);
    if (o == NULL) return FALSE;
    if (buf == NULL && n > 0) return fail(ERROR_INVALID_PARAMETER);
    DWORD e = hc_write(o->req, buf, n, written);
    return e == 0 ? TRUE : fail(e);
}

BOOL WINAPI WinHttpReceiveResponse(HINTERNET request, LPVOID reserved) {
    (void)reserved;
    struct hobj *o = hc_handle_get(request, HK_REQUEST);
    if (o == NULL) return FALSE;
    DWORD e = hc_receive(o->req);
    return e == 0 ? TRUE : fail(e);
}

BOOL WINAPI WinHttpQueryHeaders(HINTERNET request, DWORD level, LPCWSTR name, LPVOID buf, LPDWORD len, LPDWORD index) {
    struct hobj *o = hc_handle_get(request, HK_REQUEST);
    if (o == NULL) return FALSE;
    char *n = NULL;
    if ((level & 0xFFFF) == HC_Q_CUSTOM) {
        n = hc_wtoa(name, -1);
        if (n == NULL || !hc_token_ok(n, (DWORD)strlen(n))) {
            hc_free(n);
            return fail(HC_E_HEADER_NOT_FOUND);
        }
    }
    BOOL ok = hc_query(o->req, level, n, buf, len, index, TRUE);
    hc_free(n);
    return ok;
}

BOOL WINAPI WinHttpQueryDataAvailable(HINTERNET request, LPDWORD avail) {
    struct hobj *o = hc_handle_get(request, HK_REQUEST);
    if (o == NULL) return FALSE;
    DWORD n = 0, e = hc_available(o->req, &n);
    if (e != 0) return fail(e);
    if (avail != NULL) *avail = n;
    return TRUE;
}

BOOL WINAPI WinHttpReadData(HINTERNET request, LPVOID buf, DWORD n, LPDWORD read) {
    struct hobj *o = hc_handle_get(request, HK_REQUEST);
    if (o == NULL) return FALSE;
    if (buf == NULL && n > 0) return fail(ERROR_INVALID_PARAMETER);
    DWORD got = 0, e = hc_read(o->req, buf, n, &got);
    if (read != NULL) *read = got;
    return e == 0 ? TRUE : fail(e);
}

BOOL WINAPI WinHttpCloseHandle(HINTERNET h) { return hc_handle_close(h); }

BOOL WINAPI WinHttpSetTimeouts(HINTERNET h, int resolve, int connect, int send, int receive) {
    (void)resolve;
    struct hobj *o = hc_handle_get(h, HK_SESSION | HK_CONNECT | HK_REQUEST);
    if (o == NULL) return FALSE;
    if (connect < -1 || send < -1 || receive < -1) return fail(ERROR_INVALID_PARAMETER);
    /* -1 = sin límite (0 en los sockets). */
    o->connect_ms = connect == -1 ? 0 : (DWORD)connect;
    o->send_ms = send == -1 ? 0 : (DWORD)send;
    o->recv_ms = receive == -1 ? 0 : (DWORD)receive;
    hc_apply_timeouts(o);
    return TRUE;
}

BOOL WINAPI WinHttpSetOption(HINTERNET h, DWORD option, LPVOID buf, DWORD len) {
    if (h == NULL) return TRUE;   /* Opciones globales: no hay ninguna que cambie algo aquí. */
    struct hobj *o = hc_handle_get(h, HK_SESSION | HK_CONNECT | HK_REQUEST);
    if (o == NULL) return FALSE;
    DWORD v = 0;
    switch (option) {
    case WINHTTP_OPTION_SECURITY_FLAGS:
        if (!hc_set_dword(&v, buf, len)) return FALSE;
        /* No se apaga la revisión del certificado: el programa recibirá el
         * error del certificado como si no hubiera pedido nada. */
        if (v & HC_IGNORE_CERT_FLAGS) return fail(ERROR_ACCESS_DENIED);
        return TRUE;
    case WINHTTP_OPTION_CONNECT_TIMEOUT:
        if (!hc_set_dword(&o->connect_ms, buf, len)) return FALSE;
        break;
    case WINHTTP_OPTION_SEND_TIMEOUT:
        if (!hc_set_dword(&o->send_ms, buf, len)) return FALSE;
        break;
    case WINHTTP_OPTION_RECEIVE_TIMEOUT:
    case WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT:
        if (!hc_set_dword(&o->recv_ms, buf, len)) return FALSE;
        break;
    case WINHTTP_OPTION_DISABLE_FEATURE:
        if (!hc_set_dword(&v, buf, len)) return FALSE;
        if (v & WINHTTP_DISABLE_REDIRECTS) o->no_redirect = TRUE;
        break;
    case WINHTTP_OPTION_REDIRECT_POLICY:
        if (!hc_set_dword(&v, buf, len)) return FALSE;
        o->no_redirect = v == WINHTTP_OPTION_REDIRECT_POLICY_NEVER;   /* De https a http nunca, en todo caso. */
        break;
    case WINHTTP_OPTION_USER_AGENT:
        if (o->kind == HK_REQUEST || buf == NULL) return fail(HC_E_INCORRECT_HANDLE);
        hc_free(o->agent);
        o->agent = hc_wtoa(buf, (int)len);
        return TRUE;
    default:
        return TRUE;   /* Lo demás (búferes, cookies, HTTP/2...) se acepta sin cambiar nada. */
    }
    hc_apply_timeouts(o);
    return TRUE;
}

BOOL WINAPI WinHttpQueryOption(HINTERNET h, DWORD option, LPVOID buf, LPDWORD len) {
    struct hobj *o = hc_handle_get(h, HK_SESSION | HK_CONNECT | HK_REQUEST);
    if (o == NULL) return FALSE;
    if (len == NULL) return fail(ERROR_INVALID_PARAMETER);
    DWORD v;
    switch (option) {
    case WINHTTP_OPTION_SECURITY_FLAGS: v = o->req != NULL && o->req->secure ? SECURITY_FLAG_SECURE : 0; break;
    case WINHTTP_OPTION_CONNECT_TIMEOUT: v = o->connect_ms; break;
    case WINHTTP_OPTION_SEND_TIMEOUT: v = o->send_ms; break;
    case WINHTTP_OPTION_RECEIVE_TIMEOUT: v = o->recv_ms; break;
    case WINHTTP_OPTION_HANDLE_TYPE:
        v = o->kind == HK_SESSION ? WINHTTP_HANDLE_TYPE_SESSION : o->kind == HK_CONNECT ? WINHTTP_HANDLE_TYPE_CONNECT
                                                                                    : WINHTTP_HANDLE_TYPE_REQUEST;
        break;
    default:
        return fail(HC_E_BAD_OPTION);
    }
    if (buf == NULL || *len < sizeof(DWORD)) {
        *len = sizeof(DWORD);
        return fail(ERROR_INSUFFICIENT_BUFFER);
    }
    *(DWORD *)buf = v;
    *len = sizeof(DWORD);
    return TRUE;
}

BOOL WINAPI WinHttpCrackUrl(LPCWSTR url, DWORD len, DWORD flags, LPURL_COMPONENTS uc) {
    (void)flags;
    if (!hc_crack(url, len, (struct hc_urlc *)uc, TRUE, INTERNET_SCHEME_HTTP, INTERNET_SCHEME_HTTPS, TRUE)) return FALSE;
    SetLastError(0);
    return TRUE;
}

WINHTTP_STATUS_CALLBACK WINAPI WinHttpSetStatusCallback(HINTERNET h, WINHTTP_STATUS_CALLBACK cb, DWORD flags,
                                                        DWORD_PTR reserved) {
    (void)h; (void)cb; (void)flags; (void)reserved;
    return NULL;   /* Sin avisos: todo es síncrono. */
}

BOOL WINAPI WinHttpCheckPlatform(void) { return TRUE; }

BOOL WINAPI WinHttpGetIEProxyConfigForCurrentUser(WINHTTP_CURRENT_USER_IE_PROXY_CONFIG *cfg) {
    if (cfg == NULL) return fail(ERROR_INVALID_PARAMETER);
    memset(cfg, 0, sizeof(*cfg));
    return TRUE;
}

BOOL WINAPI WinHttpGetDefaultProxyConfiguration(WINHTTP_PROXY_INFO *info) {
    if (info == NULL) return fail(ERROR_INVALID_PARAMETER);
    memset(info, 0, sizeof(*info));
    info->dwAccessType = WINHTTP_ACCESS_TYPE_NO_PROXY;
    return TRUE;
}

BOOL WINAPI WinHttpGetProxyForUrl(HINTERNET session, LPCWSTR url, WINHTTP_AUTOPROXY_OPTIONS *opts,
                                  WINHTTP_PROXY_INFO *info) {
    (void)session; (void)url; (void)opts; (void)info;
    return fail(ERROR_WINHTTP_AUTODETECTION_FAILED);
}

BOOL WINAPI WinHttpDetectAutoProxyConfigUrl(DWORD flags, LPWSTR *url) {
    (void)flags;
    if (url != NULL) *url = NULL;
    return fail(ERROR_WINHTTP_AUTODETECTION_FAILED);
}
