/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Descargas por HTTP y HTTPS para la consola:
 *   descargar http://ejemplo.com/archivo.txt [ruta en el disco]
 *   descargar https://ejemplo.com/archivo.txt [ruta en el disco]
 * Sin ruta, muestra el comienzo de lo descargado. HTTPS va cifrado con TLS
 * 1.3 (tls.c) y el certificado del servidor se revisa contra las
 * autoridades de /sistema/certificados; si algo no cuadra, no se descarga.
 * Si una conexión segura se corta sin el aviso de cierre de TLS, solo se
 * acepta lo recibido si llegó entero (según Content-Length).
 *
 * La dirección se revisa antes de usarla: solo letras, números y signos
 * comunes, sin espacios ni saltos de línea (así nadie mete cabeceras
 * falsas en la petición). La respuesta se lee con límites de tamaño. */
#include "net.h"
#include "certstore.h"
#include "console.h"
#include "tls.h"
#include "heap.h"
#include "vfs.h"

void *memcpy(void *dest, const void *src, size_t n);

#define HEAD_MAX    8192
#define SHOW_MAX    2048
#define BODY_MAX    (512ull * 1024 * 1024)
#define READ_MS     15000

static bool prefix_nocase(const char *s, const char *p) {
    for (; *p; s++, p++) {
        char c = *s >= 'A' && *s <= 'Z' ? (char)(*s + 32) : *s;
        if (c != *p) return false;
    }
    return true;
}

struct url {
    char host[254];
    uint16_t port;
    bool secure;
    char path[512];
};

static bool parse_url(const char *s, struct url *u) {
    if (prefix_nocase(s, "http://")) {
        s += 7;
        u->secure = false;
    } else if (prefix_nocase(s, "https://")) {
        s += 8;
        u->secure = true;
    } else {
        return false;
    }
    size_t n = 0;
    while (*s && *s != '/' && *s != ':') {
        char c = *s++;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
              || c == '.' || c == '-' || c == '_') || n + 1 >= sizeof(u->host)) {
            return false;
        }
        u->host[n++] = c;
    }
    u->host[n] = '\0';
    if (n == 0) return false;
    u->port = u->secure ? 443 : 80;
    if (*s == ':') {
        s++;
        uint32_t p = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9') {
            p = p * 10 + (uint32_t)(*s++ - '0');
            if (++digits > 5) return false;
        }
        if (p == 0 || p > 65535) return false;
        u->port = (uint16_t)p;
    }
    n = 0;
    if (*s != '/') u->path[n++] = '/';
    while (*s) {
        unsigned char c = (unsigned char)*s++;
        if (c <= ' ' || c >= 0x7f || n + 1 >= sizeof(u->path)) return false;
        u->path[n++] = (char)c;
    }
    u->path[n] = '\0';
    return *s == '\0';
}

static size_t append(char *buf, size_t pos, size_t size, const char *s) {
    while (*s && pos + 1 < size) buf[pos++] = *s++;
    buf[pos] = '\0';
    return pos;
}

/* Busca una cabecera ("location") en la respuesta y la copia a out. */
static bool header_value(const char *head, const char *name, char *out, size_t size) {
    size_t name_len = 0;
    while (name[name_len]) name_len++;
    for (const char *p = head; *p; p++) {
        if (*p != '\n') continue;
        p++;
        if (prefix_nocase(p, name)) {
            p += name_len;
            while (*p == ' ') p++;
            size_t n = 0;
            while (*p && *p != '\r' && *p != '\n' && n + 1 < size) out[n++] = *p++;
            out[n] = '\0';
            return true;
        }
    }
    return false;
}

/* La conexión: TCP sola, o TLS encima de TCP. */
struct conn {
    struct tcp_conn *tcp;
    struct tls *tls;
};

static int64_t io_read(void *ctx, void *buf, size_t len, uint32_t timeout_ms) {
    int64_t n = tcp_read(ctx, buf, len, timeout_ms);
    if (n == NET_ETIMEOUT) return TLS_ETIMEOUT;
    return n < 0 ? TLS_EIO : n;
}

static int64_t io_write(void *ctx, const void *buf, size_t len) {
    return tcp_write(ctx, buf, len);
}

static int64_t conn_read(struct conn *c, void *buf, size_t len) {
    return c->tls != NULL ? tls_read(c->tls, buf, len, READ_MS) : tcp_read(c->tcp, buf, len, READ_MS);
}

static int64_t conn_write(struct conn *c, const void *buf, size_t len) {
    return c->tls != NULL ? tls_write(c->tls, buf, len) : tcp_write(c->tcp, buf, len);
}

static const char *conn_error(struct conn *c, int64_t err) {
    return c->tls != NULL ? tls_error_text((int)err, 0) : net_resolve_error((int)err);
}

static bool looks_binary(const uint8_t *data, size_t len) {
    size_t odd = 0;
    for (size_t i = 0; i < len && i < 512; i++) {
        if (data[i] < 0x20 && data[i] != '\n' && data[i] != '\r' && data[i] != '\t') odd++;
    }
    return odd * 20 > (len < 512 ? len : 512);
}

static void show(const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        uint8_t c = data[i];
        if (c == '\r') continue;
        console_putc(c == '\n' || c == '\t' || c >= 0x20 ? (char)c : '.');
    }
}

void net_cmd_download(char *args) {
    while (*args == ' ') args++;
    char *url_text = args;
    while (*args && *args != ' ') args++;
    if (*args) *args++ = '\0';
    while (*args == ' ') args++;
    char *file = args;
    size_t flen = 0;
    while (file[flen]) flen++;
    while (flen && file[flen - 1] == ' ') file[--flen] = '\0';
    if (flen >= 2 && file[0] == '"' && file[flen - 1] == '"') {
        file[flen - 1] = '\0';
        file++;
    }

    if (*url_text == '\0') {
        kprintf("Uso: descargar http[s]://servidor/ruta [archivo]\n");
        return;
    }
    static struct url u;
    if (!parse_url(url_text, &u)) {
        kprintf("Direccion no valida: %s (ejemplo: https://ejemplo.com/archivo.txt)\n", url_text);
        return;
    }
    ip4_t ip;
    int err = net_resolve(u.host, &ip);
    if (err != 0) {
        kprintf("No se encontro '%s': %s\n", u.host, net_resolve_error(err));
        return;
    }
    char a[16];
    net_format_ip(ip, a);
    kprintf("Conectando con %s (%s), puerto %u...\n", u.host, a, u.port);
    struct conn cn = { NULL, NULL };
    struct conn *c = &cn;
    cn.tcp = tcp_connect(ip, u.port, 10000, &err);
    if (cn.tcp == NULL) {
        kprintf("No se pudo conectar: %s\n", net_resolve_error(err));
        return;
    }
    if (u.secure) {
        const struct x509_cert *roots;
        int root_count = certs_roots(&roots);
        struct tls_io io = { cn.tcp, io_read, io_write };
        int cert_err;
        cn.tls = tls_connect(&io, u.host, certs_now(), roots, root_count, &err, &cert_err);
        if (cn.tls == NULL) {
            kprintf("Conexion segura rechazada: %s.\n", tls_error_text(err, cert_err));
            if (err == TLS_ECERT) kprintf("No se descargo nada: el sitio podria no ser quien dice ser.\n");
            tcp_close(cn.tcp);
            return;
        }
        kprintf("Conexion segura: %s (certificado de %s revisado)\n", tls_cipher_name(cn.tls), u.host);
    }
    static char req[1024];
    size_t r = 0;
    r = append(req, r, sizeof(req), "GET ");
    r = append(req, r, sizeof(req), u.path);
    r = append(req, r, sizeof(req), " HTTP/1.0\r\nHost: ");
    r = append(req, r, sizeof(req), u.host);
    r = append(req, r, sizeof(req), "\r\nUser-Agent: MONE/0.1\r\nAccept: */*\r\nConnection: close\r\n\r\n");
    int64_t w = conn_write(c, req, r);
    if (w < 0) {
        kprintf("No se pudo mandar la peticion: %s\n", conn_error(c, w));
        goto out_conn;
    }

    /* Cabeceras: hasta la línea vacía. */
    char *head = kmalloc(HEAD_MAX + 1);
    uint8_t *buf = kmalloc(65536);
    if (head == NULL || buf == NULL) {
        kfree(head);
        kfree(buf);
        kprintf("No hay memoria.\n");
        goto out_conn;
    }
    size_t hlen = 0, body_start = 0;
    while (body_start == 0) {
        int64_t n = conn_read(c, head + hlen, HEAD_MAX - hlen);
        if (n <= 0) break;
        hlen += (size_t)n;
        head[hlen] = '\0';
        for (size_t i = 3; i < hlen; i++) {
            if (head[i - 3] == '\r' && head[i - 2] == '\n' && head[i - 1] == '\r' && head[i] == '\n') {
                body_start = i + 1;
                break;
            }
        }
        if (body_start == 0 && hlen == HEAD_MAX) break;
    }
    int status = 0;
    if (body_start != 0 && prefix_nocase(head, "http/1.") && hlen > 12) {
        for (int i = 9; i < 12; i++) {
            if (head[i] < '0' || head[i] > '9') { status = 0; break; }
            status = status * 10 + (head[i] - '0');
        }
    }
    if (status == 0) {
        kprintf("El servidor no contesto con HTTP valido.\n");
        goto out;
    }
    head[body_start - 1] = '\0';
    if (status >= 300 && status < 400) {
        char loc[256];
        if (header_value(head, "location:", loc, sizeof(loc))) {
            kprintf("La pagina se movio (%d) a: %s\n", status, loc);
            goto out;
        }
    }
    if (status != 200) {
        kprintf("El servidor contesto %d: no se descarga nada.\n", status);
        goto out;
    }
    /* Largo anunciado (para saber si una conexión segura cortada llegó entera). */
    int64_t expected = -1;
    char clen[24];
    if (header_value(head, "content-length:", clen, sizeof(clen))) {
        expected = 0;
        for (char *p = clen; *p; p++) {
            if (*p < '0' || *p > '9' || expected > (int64_t)BODY_MAX) { expected = -1; break; }
            expected = expected * 10 + (*p - '0');
        }
    }

    struct vfs_file *out_file = NULL;
    if (*file) {
        int verr;
        out_file = vfs_open(file, VFS_WRITE | VFS_CREATE | VFS_TRUNCATE, &verr);
        if (out_file == NULL) {
            kprintf("No se pudo crear '%s': %s.\n", file, vfs_error_text(verr));
            goto out;
        }
    }
    uint64_t total = 0;
    size_t shown = 0;
    bool ok = true;
    size_t pending = hlen - body_start;
    memcpy(buf, head + body_start, pending);
    for (;;) {
        if (pending > 0) {
            if (total + pending > BODY_MAX) {
                kprintf("\nEl archivo es demasiado grande (mas de 512 MiB).\n");
                ok = false;
                break;
            }
            if (out_file != NULL) {
                if (vfs_write(out_file, buf, pending) != (int64_t)pending) {
                    kprintf("No se pudo escribir en '%s' (disco lleno?).\n", file);
                    ok = false;
                    break;
                }
            } else if (shown == 0 && total == 0 && looks_binary(buf, pending)) {
                kprintf("(Es un archivo binario: no se muestra. Para guardarlo: descargar <url> <archivo>)\n");
                shown = SHOW_MAX;
            } else if (shown < SHOW_MAX) {
                size_t n = pending < SHOW_MAX - shown ? pending : SHOW_MAX - shown;
                show(buf, n);
                shown += n;
            }
            total += pending;
        }
        int64_t n = conn_read(c, buf, 65536);
        if (n == 0) break;
        if (n == TLS_ETRUNC && expected >= 0 && total == (uint64_t)expected) break;   /* Llegó todo. */
        if (n < 0) {
            kprintf("\nLa descarga se corto: %s\n", conn_error(c, n));
            ok = false;
            break;
        }
        pending = (size_t)n;
    }
    if (out_file != NULL) {
        vfs_close(out_file);
        if (ok) kprintf("Descargado: %s (%lu bytes)\n", file, total);
    } else if (ok) {
        kprintf("\n(%lu bytes en total%s)\n", total,
                total > SHOW_MAX ? "; para guardarlo: descargar <url> <archivo>" : "");
    }
    if (ok && expected >= 0 && total != (uint64_t)expected) {
        kprintf("Aviso: llegaron %lu bytes y el servidor anuncio %ld.\n", total, (long)expected);
    }
out:
    kfree(head);
    kfree(buf);
out_conn:
    if (cn.tls != NULL) tls_close(cn.tls);
    tcp_close(cn.tcp);
}
