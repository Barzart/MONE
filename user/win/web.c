/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Un programa de Windows que baja páginas con WinHTTP y WinINet, como lo
 * haría cualquier programa (un instalador, un juego que busca
 * actualizaciones...). Prueba HTTPS con los servidores de prueba de
 * scripts/servidor-https.py (10.0.2.101) y HTTP con scripts/servidor-http.py
 * (10.0.2.100), y que los certificados malos se rechacen.
 *
 *   web.exe   -> "Web: todo correcto" y código 0, o el número del paso que falló. */
#include <windows.h>
#include <winhttp.h>
#include <stdio.h>
#include <string.h>

/* wininet.h y winhttp.h no se llevan bien juntos: lo poco de WinINet que se
 * usa se declara aquí. */
typedef void *HINET;
__declspec(dllimport) HINET WINAPI InternetOpenA(LPCSTR, DWORD, LPCSTR, LPCSTR, DWORD);
__declspec(dllimport) HINET WINAPI InternetOpenUrlA(HINET, LPCSTR, LPCSTR, DWORD, DWORD, DWORD_PTR);
__declspec(dllimport) BOOL WINAPI InternetReadFile(HINET, LPVOID, DWORD, LPDWORD);
__declspec(dllimport) BOOL WINAPI InternetCloseHandle(HINET);
__declspec(dllimport) BOOL WINAPI HttpQueryInfoA(HINET, DWORD, LPVOID, LPDWORD, LPDWORD);
#define HTTP_QUERY_STATUS_CODE_ 19
#define HTTP_QUERY_CUSTOM_ 65535

static const char HOLA[] = "Hola desde el servidor de prueba. \xc3\x91" "and\xc3\xba y camar\xc3\xb3n.\n";
static const char TROZOS[] = "Hola en trozos. \xc3\x91" "and\xc3\xba.\n";

static int paso;

static int falla(const char *que, DWORD err) {
    printf("Web: FALLO en el paso %d, %s (error %lu)\n", paso, que, (unsigned long)err);
    return paso;
}

/* WinHTTP: GET de https://10.0.2.101:<puerto><ruta>. Devuelve el error de
 * Windows (0 si todo bien) y el cuerpo en buf. */
static DWORD winhttp_get(HINTERNET ses, INTERNET_PORT port, const WCHAR *path, char *buf, DWORD max, DWORD *len,
                         DWORD *status) {
    DWORD err = 0;
    *len = 0;
    HINTERNET con = WinHttpConnect(ses, L"10.0.2.101", port, 0);
    HINTERNET req = con ? WinHttpOpenRequest(con, L"GET", path, NULL, WINHTTP_NO_REFERER,
                                             WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : NULL;
    if (req == NULL) {
        err = GetLastError();
        goto fin;
    }
    if (!WinHttpSendRequest(req, L"X-Programa: web.exe\r\n", (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
     || !WinHttpReceiveResponse(req, NULL)) {
        err = GetLastError();
        goto fin;
    }
    DWORD sz = sizeof(*status);
    if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                             status, &sz, WINHTTP_NO_HEADER_INDEX)) {
        err = GetLastError();
        goto fin;
    }
    for (;;) {
        DWORD avail = 0, got = 0;
        if (!WinHttpQueryDataAvailable(req, &avail)) { err = GetLastError(); break; }
        if (avail == 0) break;
        if (avail > max - *len) avail = max - *len;
        if (avail == 0) { err = ERROR_INSUFFICIENT_BUFFER; break; }
        if (!WinHttpReadData(req, buf + *len, avail, &got)) { err = GetLastError(); break; }
        *len += got;
    }
fin:
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    return err;
}

static int winhttp_pruebas(void) {
    static char buf[4096];
    DWORD len, status, err;
    HINTERNET ses = WinHttpOpen(L"web.exe de MONE", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                WINHTTP_NO_PROXY_BYPASS, 0);
    paso = 1;
    if (ses == NULL) return falla("WinHttpOpen", GetLastError());
    WinHttpSetTimeouts(ses, 10000, 10000, 10000, 10000);

    /* HTTPS con ChaCha20 y certificado ECDSA. */
    paso = 2;
    err = winhttp_get(ses, 443, L"/hola.txt", buf, sizeof(buf), &len, &status);
    if (err) return falla("WinHTTP https://10.0.2.101/hola.txt", err);
    if (status != 200 || len != strlen(HOLA) || memcmp(buf, HOLA, len) != 0) return falla("WinHTTP: hola.txt llego mal", status);
    printf("WinHTTP: HTTPS correcto: %.*s", (int)len, buf);

    /* HTTPS con AES-GCM y certificado RSA, con una redirección (301 a :443). */
    paso = 3;
    err = winhttp_get(ses, 444, L"/mover", buf, sizeof(buf), &len, &status);
    if (err) return falla("WinHTTP https://10.0.2.101:444/mover", err);
    if (status != 200 || len != strlen(HOLA) || memcmp(buf, HOLA, len) != 0) return falla("WinHTTP: la redireccion llego mal", status);
    printf("WinHTTP: redireccion segura correcta\n");

    /* Certificados malos: cada uno con su error, y nada descargado. */
    static const struct { INTERNET_PORT port; DWORD err; const char *que; } malos[] = {
        { 445, ERROR_WINHTTP_SECURE_CERT_DATE_INVALID, "vencido" },
        { 446, ERROR_WINHTTP_SECURE_CERT_CN_INVALID, "de otro sitio" },
        { 447, ERROR_WINHTTP_SECURE_INVALID_CA, "de una autoridad desconocida" },
        { 448, ERROR_WINHTTP_SECURE_FAILURE, "firmado por quien no es autoridad" },
        { 449, ERROR_WINHTTP_SECURE_FAILURE, "servidor TLS 1.2" },
    };
    for (unsigned i = 0; i < sizeof(malos) / sizeof(malos[0]); i++) {
        paso = 4 + (int)i;
        err = winhttp_get(ses, malos[i].port, L"/hola.txt", buf, sizeof(buf), &len, &status);
        if (len != 0) return falla("WinHTTP descargo algo con un certificado malo", err);
        /* 448 puede dar INVALID_CA o SECURE_FAILURE: los dos rechazan. */
        if (err != malos[i].err && !(malos[i].port == 448 && err == ERROR_WINHTTP_SECURE_INVALID_CA))
            return falla(malos[i].que, err);
        printf("WinHTTP: rechazado (%s), error %lu\n", malos[i].que, (unsigned long)err);
    }

    /* Pedir "ignora los errores del certificado" no se permite. */
    paso = 9;
    HINTERNET con = WinHttpConnect(ses, L"10.0.2.101", 445, 0);
    HINTERNET req = WinHttpOpenRequest(con, L"GET", L"/hola.txt", NULL, NULL, NULL, WINHTTP_FLAG_SECURE);
    DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID | SECURITY_FLAG_IGNORE_CERT_CN_INVALID;
    if (WinHttpSetOption(req, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof(flags))) return falla("se acepto ignorar el certificado", 0);
    if (WinHttpSendRequest(req, NULL, 0, NULL, 0, 0, 0)) return falla("se conecto a un sitio con certificado vencido", 0);
    WinHttpCloseHandle(req);
    WinHttpCloseHandle(con);
    printf("WinHTTP: no se deja ignorar el certificado\n");

    /* Partir una dirección. */
    paso = 10;
    URL_COMPONENTS uc;
    memset(&uc, 0, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    uc.dwHostNameLength = uc.dwUrlPathLength = uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(L"https://prueba.mone:8443/a/b.txt?x=1", 0, 0, &uc)) return falla("WinHttpCrackUrl", GetLastError());
    if (uc.nScheme != INTERNET_SCHEME_HTTPS || uc.nPort != 8443 || uc.dwHostNameLength != 11
     || wcsncmp(uc.lpszHostName, L"prueba.mone", 11) != 0 || uc.dwUrlPathLength != 8 || uc.dwExtraInfoLength != 4)
        return falla("WinHttpCrackUrl partio mal", 0);
    WinHttpCloseHandle(ses);
    printf("WinHTTP: todo correcto\n");
    return 0;
}

static int wininet_pruebas(void) {
    static char buf[8192];
    paso = 11;
    HINET ses = InternetOpenA("web.exe de MONE", 0, NULL, NULL, 0);
    if (ses == NULL) return falla("InternetOpenA", GetLastError());

    /* 1 MiB por HTTPS, comparado byte a byte. */
    paso = 12;
    HINET h = InternetOpenUrlA(ses, "https://10.0.2.101/grande.bin", NULL, 0, 0, 0);
    if (h == NULL) return falla("InternetOpenUrlA https://10.0.2.101/grande.bin", GetLastError());
    DWORD total = 0, got;
    for (;;) {
        if (!InternetReadFile(h, buf, sizeof(buf), &got)) return falla("InternetReadFile", GetLastError());
        if (got == 0) break;
        for (DWORD i = 0; i < got; i++) {
            DWORD k = total + i;
            if ((unsigned char)buf[i] != ((k * 7 + (k >> 9)) & 0xFF)) return falla("grande.bin llego cambiado", k);
        }
        total += got;
    }
    InternetCloseHandle(h);
    if (total != 1048576) return falla("grande.bin llego incompleto", total);
    printf("WinINet: 1 MiB por HTTPS correcto\n");

    /* HTTP en trozos (chunked). */
    paso = 13;
    h = InternetOpenUrlA(ses, "http://10.0.2.100/trozos", NULL, 0, 0, 0);
    if (h == NULL) return falla("InternetOpenUrlA http://10.0.2.100/trozos", GetLastError());
    if (!InternetReadFile(h, buf, sizeof(buf), &got)) return falla("InternetReadFile (trozos)", GetLastError());
    if (got != strlen(TROZOS) || memcmp(buf, TROZOS, got) != 0) return falla("los trozos llegaron mal", got);
    InternetCloseHandle(h);
    printf("WinINet: HTTP en trozos correcto\n");

    /* Una descarga cortada no se da por buena. */
    paso = 14;
    h = InternetOpenUrlA(ses, "http://10.0.2.100/corto", NULL, 0, 0, 0);
    if (h == NULL) return falla("InternetOpenUrlA http://10.0.2.100/corto", GetLastError());
    total = 0;
    DWORD err = 0;
    for (;;) {
        if (!InternetReadFile(h, buf, sizeof(buf), &got)) { err = GetLastError(); break; }
        if (got == 0) break;
        total += got;
    }
    InternetCloseHandle(h);
    if (err == 0) return falla("una descarga cortada se dio por completa", total);
    printf("WinINet: descarga cortada detectada (error %lu)\n", (unsigned long)err);

    /* El código de estado y una cabecera propia. */
    paso = 15;
    h = InternetOpenUrlA(ses, "http://10.0.2.100/otro", NULL, 0, 0, 0);
    if (h == NULL) return falla("InternetOpenUrlA http://10.0.2.100/otro", GetLastError());
    char st[16];
    DWORD sl = sizeof(st);
    if (!HttpQueryInfoA(h, HTTP_QUERY_STATUS_CODE_, st, &sl, NULL)) return falla("HttpQueryInfoA", GetLastError());
    if (strcmp(st, "404") != 0) return falla("el codigo no es 404", 0);
    char cl[32] = "Content-Length";
    sl = sizeof(cl);
    if (!HttpQueryInfoA(h, HTTP_QUERY_CUSTOM_, cl, &sl, NULL) || strcmp(cl, "10") != 0) return falla("cabecera Content-Length", GetLastError());
    InternetCloseHandle(h);
    printf("WinINet: codigo 404 y cabeceras correctos\n");

    /* Certificado de otro sitio por WinINet. */
    paso = 16;
    h = InternetOpenUrlA(ses, "https://10.0.2.101:446/hola.txt", NULL, 0, 0x00001000 | 0x00002000, 0);
    if (h != NULL) return falla("WinINet acepto un certificado de otro sitio", 0);
    err = GetLastError();
    if (err != 12038) return falla("WinINet: error de certificado inesperado", err);
    printf("WinINet: certificado de otro sitio rechazado\n");
    InternetCloseHandle(ses);
    return 0;
}

int main(void) {
    int r = winhttp_pruebas();
    if (r == 0) r = wininet_pruebas();
    if (r == 0) printf("Web: todo correcto\n");
    return r;
}
