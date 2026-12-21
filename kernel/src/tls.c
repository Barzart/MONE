/* SPDX-License-Identifier: GPL-2.0-or-later */
/* TLS 1.3 (RFC 8446), solo como cliente y solo lo más seguro:
 *  - acuerdo de claves X25519, cifrado ChaCha20-Poly1305 o AES-128-GCM;
 *  - nada de TLS 1.2 o anterior, ni reanudar sesiones (0-RTT), ni
 *    compresión: menos código, menos ataques conocidos;
 *  - el certificado se revisa siempre (x509.c); si no cuadra, no hay
 *    conexión (no hay botón de "continuar de todos modos" en el kernel);
 *  - cada registro se mide antes de leerlo, y si uno llega alterado la
 *    conexión se corta.
 * Los secretos se borran de la memoria al cerrar. */
#include "tls.h"
#include "aead.h"
#include "crypto.h"
#include "random.h"
#include "x25519.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);
void *kzalloc(size_t size);
void kfree(void *p);

#define REC_MAX     (16384 + 256)   /* Registro cifrado más grande permitido. */
#define HS_MAX      65536           /* Mensaje de saludo más grande (cadena de certificados). */
#define MAX_CERTS   8
#define IO_MS       15000

enum { CT_CCS = 20, CT_ALERT = 21, CT_HANDSHAKE = 22, CT_APP = 23 };
enum { HS_CLIENT_HELLO = 1, HS_SERVER_HELLO = 2, HS_NEW_TICKET = 4, HS_EE = 8, HS_CERT = 11,
       HS_CERT_REQ = 13, HS_CV = 15, HS_FINISHED = 20, HS_KEY_UPDATE = 24 };

struct dir {
    struct aead aead;
    uint8_t iv[12];
    uint64_t seq;
    bool on;
    uint8_t secret[32];
};

struct tls {
    struct tls_io io;
    enum aead_kind kind;
    struct dir rd, wr;
    struct sha256 transcript;
    /* Registro leído (y descifrado en el mismo lugar). */
    uint8_t rec[5 + REC_MAX];
    const uint8_t *app;          /* Datos de la aplicación pendientes de entregar. */
    size_t app_len;
    uint8_t hs[HS_MAX];          /* Mensajes de saludo a medio llegar. */
    size_t hs_len;
    bool closed;
    bool done;                   /* Saludo terminado. */
    int error;                   /* Error que ya cortó la conexión (0 = ninguno). */
    bool need_key_update;
    uint8_t out[5 + 16384 + 1 + 16];
};

/* ---- HKDF (RFC 5869) con SHA-256 ---- */

static void hkdf_extract(const uint8_t *salt, size_t salt_len, const uint8_t *ikm, size_t ikm_len, uint8_t out[32]) {
    hmac_sha256(salt, salt_len, ikm, ikm_len, out);
}

static void expand_label(const uint8_t secret[32], const char *label, const uint8_t *ctx, size_t ctx_len,
                         uint8_t *out, size_t len) {
    uint8_t info[2 + 1 + 6 + 32 + 1 + 64 + 1];
    size_t llen = 0;
    while (label[llen]) llen++;
    size_t n = 0;
    info[n++] = (uint8_t)(len >> 8);
    info[n++] = (uint8_t)len;
    info[n++] = (uint8_t)(6 + llen);
    memcpy(info + n, "tls13 ", 6);
    n += 6;
    memcpy(info + n, label, llen);
    n += llen;
    info[n++] = (uint8_t)ctx_len;
    if (ctx_len > 0) memcpy(info + n, ctx, ctx_len);
    n += ctx_len;
    /* Una sola vuelta alcanza: nunca se piden más de 32 bytes. */
    info[n++] = 1;
    uint8_t t[32];
    hmac_sha256(secret, 32, info, n, t);
    memcpy(out, t, len);
    crypto_wipe(t, sizeof(t));
    crypto_wipe(info, sizeof(info));
}

static void transcript_hash(const struct tls *t, uint8_t out[32]) {
    struct sha256 copy = t->transcript;
    sha256_final(&copy, out);
}

static void set_keys(struct tls *t, struct dir *d, const uint8_t secret[32]) {
    uint8_t key[32];
    size_t klen = t->kind == AEAD_CHACHA20_POLY1305 ? 32 : 16;
    memcpy(d->secret, secret, 32);
    expand_label(secret, "key", NULL, 0, key, klen);
    expand_label(secret, "iv", NULL, 0, d->iv, 12);
    aead_init(&d->aead, t->kind, key);
    d->seq = 0;
    d->on = true;
    crypto_wipe(key, sizeof(key));
}

static void nonce_for(const struct dir *d, uint8_t nonce[12]) {
    memcpy(nonce, d->iv, 12);
    for (int i = 0; i < 8; i++) nonce[11 - i] ^= (uint8_t)(d->seq >> (8 * i));
}

/* ---- Registros ---- */

static int read_full(struct tls *t, uint8_t *buf, size_t n, uint32_t first_ms) {
    size_t got = 0;
    while (got < n) {
        int64_t r = t->io.read(t->io.ctx, buf + got, n - got, got == 0 ? first_ms : IO_MS);
        if (r == 0) return got == 0 ? 0 : TLS_EIO;
        if (r < 0) return got == 0 && r == TLS_ETIMEOUT ? TLS_ETIMEOUT : TLS_EIO;
        got += (size_t)r;
    }
    return 1;
}

static int send_record_locked(struct tls *t, uint8_t type, const uint8_t *data, size_t len);

static int send_record(struct tls *t, uint8_t type, const uint8_t *data, size_t len) {
    if (t->io.lock != NULL) t->io.lock(t->io.ctx);
    int r = send_record_locked(t, type, data, len);
    if (t->io.unlock != NULL) t->io.unlock(t->io.ctx);
    return r;
}

static int send_record_locked(struct tls *t, uint8_t type, const uint8_t *data, size_t len) {
    uint8_t *o = t->out;
    if (!t->wr.on) {
        o[0] = type;
        o[1] = 3;
        o[2] = type == CT_HANDSHAKE && data[0] == HS_CLIENT_HELLO ? 1 : 3;
        o[3] = (uint8_t)(len >> 8);
        o[4] = (uint8_t)len;
        memcpy(o + 5, data, len);
        return t->io.write(t->io.ctx, o, 5 + len) < 0 ? TLS_EIO : 0;
    }
    size_t inner = len + 1, total = inner + AEAD_TAG;
    o[0] = CT_APP;
    o[1] = 3;
    o[2] = 3;
    o[3] = (uint8_t)(total >> 8);
    o[4] = (uint8_t)total;
    memcpy(o + 5, data, len);
    o[5 + len] = type;
    uint8_t nonce[12];
    nonce_for(&t->wr, nonce);
    aead_seal(&t->wr.aead, nonce, o, 5, o + 5, inner, o + 5, o + 5 + inner);
    t->wr.seq++;
    return t->io.write(t->io.ctx, o, 5 + total) < 0 ? TLS_EIO : 0;
}

static void send_alert(struct tls *t, uint8_t desc) {
    uint8_t a[2] = { 2, desc };
    send_record(t, CT_ALERT, a, 2);
}

/* Lee un registro; deja el contenido en *data. Devuelve el tipo, 0 si la
 * conexión cerró, o un error. */
static int read_record(struct tls *t, const uint8_t **data, size_t *len, uint32_t first_ms) {
    for (;;) {
        uint8_t *h = t->rec;
        int r = read_full(t, h, 5, first_ms);
        if (r <= 0) return r;
        size_t n = (size_t)h[3] << 8 | h[4];
        uint8_t type = h[0];
        if (h[1] != 3 || n == 0 || n > REC_MAX) return TLS_EPROTO;
        if ((r = read_full(t, h + 5, n, IO_MS)) <= 0) return r == 0 ? TLS_EIO : r;
        if (type == CT_CCS) {
            /* Solo por compatibilidad durante el saludo: un byte 1, y se ignora. */
            if (n != 1 || h[5] != 1 || t->done) return TLS_EPROTO;
            continue;
        }
        if (!t->rd.on) {
            if (type != CT_HANDSHAKE && type != CT_ALERT) return TLS_EPROTO;
            if (n > 16384) return TLS_EPROTO;
            *data = h + 5;
            *len = n;
            return type;
        }
        if (type != CT_APP || n < AEAD_TAG + 1) return TLS_EPROTO;
        uint8_t nonce[12];
        nonce_for(&t->rd, nonce);
        size_t clen = n - AEAD_TAG;
        if (!aead_open(&t->rd.aead, nonce, h, 5, h + 5, clen, h + 5 + clen, h + 5)) return TLS_EMAC;
        t->rd.seq++;
        /* Quitar el relleno de ceros; el último byte es el tipo real. */
        while (clen > 0 && h[5 + clen - 1] == 0) clen--;
        if (clen == 0 || clen - 1 > 16384) return TLS_EPROTO;
        *data = h + 5;
        *len = clen - 1;
        return h[5 + clen - 1];
    }
}

/* Saca el siguiente mensaje de saludo entero (lee más registros si falta). */
static int next_handshake(struct tls *t, uint8_t *type, const uint8_t **body, size_t *len) {
    for (;;) {
        if (t->hs_len >= 4) {
            size_t n = (size_t)t->hs[1] << 16 | (size_t)t->hs[2] << 8 | t->hs[3];
            if (n > HS_MAX - 4) return TLS_EPROTO;
            if (t->hs_len >= 4 + n) {
                *type = t->hs[0];
                *body = t->hs + 4;
                *len = n;
                return 0;
            }
        }
        const uint8_t *d;
        size_t n;
        int r = read_record(t, &d, &n, IO_MS);
        if (r == 0) return TLS_EIO;
        if (r < 0) return r;
        if (r == CT_ALERT) {
            /* protocol_version: el servidor no habla TLS 1.3. */
            return n == 2 && d[1] == 70 ? TLS_EOLD : TLS_EALERT;
        }
        if (r != CT_HANDSHAKE || n > HS_MAX - t->hs_len) return TLS_EPROTO;
        memcpy(t->hs + t->hs_len, d, n);
        t->hs_len += n;
    }
}

/* Quita el mensaje ya usado y lo suma al resumen del saludo. */
static void consume_handshake(struct tls *t, size_t body_len, bool add) {
    size_t n = 4 + body_len;
    if (add) sha256_update(&t->transcript, t->hs, n);
    for (size_t i = n; i < t->hs_len; i++) t->hs[i - n] = t->hs[i];
    t->hs_len -= n;
}

/* ---- Lectura de campos ---- */

struct rd {
    const uint8_t *p;
    size_t len;
    bool bad;
};

static uint32_t take(struct rd *r, int bytes) {
    if (r->bad || r->len < (size_t)bytes) {
        r->bad = true;
        return 0;
    }
    uint32_t v = 0;
    for (int i = 0; i < bytes; i++) v = v << 8 | r->p[i];
    r->p += bytes;
    r->len -= (size_t)bytes;
    return v;
}

static struct rd sub(struct rd *r, size_t n) {
    struct rd s = { r->p, n, false };
    if (r->bad || r->len < n) {
        r->bad = true;
        s.bad = true;
        s.len = 0;
        return s;
    }
    r->p += n;
    r->len -= n;
    return s;
}

/* ---- Saludo ---- */

static const uint8_t hrr_random[32] = {
    0xcf, 0x21, 0xad, 0x74, 0xe5, 0x9a, 0x61, 0x11, 0xbe, 0x1d, 0x8c, 0x02, 0x1e, 0x65, 0xb8, 0x91,
    0xc2, 0xa2, 0x11, 0x16, 0x7a, 0xbb, 0x8c, 0x5e, 0x07, 0x9e, 0x09, 0xe2, 0xc8, 0xa8, 0x33, 0x9c,
};

static const uint16_t sig_algs[] = { 0x0403, 0x0503, 0x0804, 0x0805, 0x0806, 0x0401, 0x0501, 0x0601 };

static bool is_ip(const char *h) {
    for (; *h; h++) {
        if ((*h < '0' || *h > '9') && *h != '.') return false;
    }
    return true;
}

static size_t put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
    return 2;
}

static size_t build_client_hello(uint8_t *m, const char *host, const uint8_t pub[32], const uint8_t sid[32]) {
    size_t n = 4;
    n += put16(m + n, 0x0303);
    random_bytes(m + n, 32);
    n += 32;
    m[n++] = 32;
    memcpy(m + n, sid, 32);
    n += 32;
    n += put16(m + n, 4);
    n += put16(m + n, 0x1303);   /* TLS_CHACHA20_POLY1305_SHA256 */
    n += put16(m + n, 0x1301);   /* TLS_AES_128_GCM_SHA256 */
    m[n++] = 1;
    m[n++] = 0;
    size_t ext_at = n;
    n += 2;
    size_t hlen = 0;
    while (host[hlen]) hlen++;
    if (!is_ip(host)) {
        n += put16(m + n, 0);    /* server_name */
        n += put16(m + n, (uint16_t)(hlen + 5));
        n += put16(m + n, (uint16_t)(hlen + 3));
        m[n++] = 0;
        n += put16(m + n, (uint16_t)hlen);
        memcpy(m + n, host, hlen);
        n += hlen;
    }
    n += put16(m + n, 10);       /* supported_groups: x25519 */
    n += put16(m + n, 4);
    n += put16(m + n, 2);
    n += put16(m + n, 0x001d);
    n += put16(m + n, 13);       /* signature_algorithms */
    n += put16(m + n, (uint16_t)(2 + 2 * (sizeof(sig_algs) / 2)));
    n += put16(m + n, (uint16_t)(2 * (sizeof(sig_algs) / 2)));
    for (size_t i = 0; i < sizeof(sig_algs) / 2; i++) n += put16(m + n, sig_algs[i]);
    n += put16(m + n, 43);       /* supported_versions: solo TLS 1.3 */
    n += put16(m + n, 3);
    m[n++] = 2;
    n += put16(m + n, 0x0304);
    n += put16(m + n, 51);       /* key_share */
    n += put16(m + n, 38);
    n += put16(m + n, 36);
    n += put16(m + n, 0x001d);
    n += put16(m + n, 32);
    memcpy(m + n, pub, 32);
    n += 32;
    put16(m + ext_at, (uint16_t)(n - ext_at - 2));
    m[0] = HS_CLIENT_HELLO;
    m[1] = 0;
    m[2] = (uint8_t)((n - 4) >> 8);
    m[3] = (uint8_t)(n - 4);
    return n;
}

static int parse_server_hello(struct tls *t, const uint8_t *body, size_t len, const uint8_t sid[32],
                              uint8_t server_pub[32]) {
    struct rd r = { body, len, false };
    if (take(&r, 2) != 0x0303) return TLS_EPROTO;
    struct rd random = sub(&r, 32);
    if (!random.bad && crypto_equal(random.p, hrr_random, 32)) return TLS_EGROUP;
    struct rd s = sub(&r, take(&r, 1));
    if (s.bad || s.len != 32 || !crypto_equal(s.p, sid, 32)) return TLS_EPROTO;
    uint32_t suite = take(&r, 2);
    if (take(&r, 1) != 0) return TLS_EPROTO;
    struct rd ext = sub(&r, take(&r, 2));
    if (r.bad || r.len != 0) return TLS_EPROTO;
    if (suite == 0x1303) t->kind = AEAD_CHACHA20_POLY1305;
    else if (suite == 0x1301) t->kind = AEAD_AES128_GCM;
    else return TLS_EPROTO;
    bool version = false, share = false;
    while (ext.len > 0 && !ext.bad) {
        uint32_t type = take(&ext, 2);
        struct rd e = sub(&ext, take(&ext, 2));
        if (type == 43) {
            if (take(&e, 2) != 0x0304 || e.len != 0 || version) return TLS_EPROTO;
            version = true;
        } else if (type == 51) {
            if (take(&e, 2) != 0x001d) return TLS_EGROUP;
            struct rd k = sub(&e, take(&e, 2));
            if (k.bad || k.len != 32 || e.len != 0 || share) return TLS_EPROTO;
            memcpy(server_pub, k.p, 32);
            share = true;
        } else {
            return TLS_EPROTO;   /* No pedimos nada más (ni sesiones guardadas). */
        }
    }
    if (ext.bad) return TLS_EPROTO;
    if (!version) return TLS_EOLD;
    if (!share) return TLS_EPROTO;
    return 0;
}

static int parse_certificates(const uint8_t *body, size_t len, struct x509_cert *certs, int *count) {
    struct rd r = { body, len, false };
    struct rd ctx = sub(&r, take(&r, 1));
    if (ctx.len != 0) return TLS_EPROTO;
    struct rd list = sub(&r, take(&r, 3));
    if (r.bad || r.len != 0) return TLS_EPROTO;
    *count = 0;
    while (list.len > 0 && !list.bad) {
        struct rd c = sub(&list, take(&list, 3));
        sub(&list, take(&list, 2));   /* Extensiones del certificado: se ignoran. */
        if (c.bad || list.bad) return TLS_EPROTO;
        if (*count < MAX_CERTS) {
            if (!x509_parse(c.p, c.len, &certs[*count])) return TLS_ECERT;
            (*count)++;
        }
    }
    return list.bad || *count == 0 ? TLS_EPROTO : 0;
}

static int alert_for(int cert_err) {
    switch (cert_err) {
    case X509_EEXPIRED:
    case X509_ENOTYET: return 45;    /* certificate_expired */
    case X509_EUNTRUSTED:
    case X509_ENOROOTS: return 48;   /* unknown_ca */
    case X509_EWEAK: return 43;      /* unsupported_certificate */
    default: return 42;              /* bad_certificate */
    }
}

static int handshake(struct tls *t, const char *host, uint64_t now, const struct x509_cert *roots,
                     int root_count, int *cert_err) {
    uint8_t priv[32], pub[32], sid[32], server_pub[32], shared[32];
    uint8_t hs_secret[32], c_hs[32], s_hs[32], master[32], h[32], tmp[32];
    static const uint8_t zeros[32];
    int err;
    random_bytes(priv, 32);
    random_bytes(sid, 32);
    x25519_public(pub, priv);
    sha256_init(&t->transcript);

    uint8_t *ch = t->out + 64;   /* El ClientHello cabe de sobra en el búfer de salida. */
    size_t chlen = build_client_hello(ch, host, pub, sid);
    sha256_update(&t->transcript, ch, chlen);
    memcpy(t->rec, ch, chlen);
    if ((err = send_record(t, CT_HANDSHAKE, t->rec, chlen)) != 0) goto out;

    /* ServerHello */
    uint8_t type;
    const uint8_t *body;
    size_t len;
    if ((err = next_handshake(t, &type, &body, &len)) != 0) goto out;
    if (type != HS_SERVER_HELLO) { err = TLS_EPROTO; goto out; }
    if ((err = parse_server_hello(t, body, len, sid, server_pub)) != 0) goto out;
    consume_handshake(t, len, true);
    if (t->hs_len != 0) { err = TLS_EPROTO; goto out; }   /* Nada puede venir sin cifrar después. */
    x25519(shared, priv, server_pub);
    if (crypto_equal(shared, zeros, 32)) { err = TLS_EPROTO; goto out; }

    /* Claves del saludo. */
    uint8_t early[32], derived[32], empty_hash[32];
    sha256(NULL, 0, empty_hash);
    hkdf_extract(zeros, 32, zeros, 32, early);
    expand_label(early, "derived", empty_hash, 32, derived, 32);
    hkdf_extract(derived, 32, shared, 32, hs_secret);
    transcript_hash(t, h);
    expand_label(hs_secret, "c hs traffic", h, 32, c_hs, 32);
    expand_label(hs_secret, "s hs traffic", h, 32, s_hs, 32);
    set_keys(t, &t->rd, s_hs);

    /* EncryptedExtensions */
    if ((err = next_handshake(t, &type, &body, &len)) != 0) goto out;
    if (type != HS_EE) { err = TLS_EPROTO; goto out; }
    {
        struct rd r = { body, len, false };
        struct rd e = sub(&r, take(&r, 2));
        while (e.len > 0 && !e.bad) {
            take(&e, 2);
            sub(&e, take(&e, 2));
        }
        if (r.bad || r.len != 0 || e.bad) { err = TLS_EPROTO; goto out; }
    }
    consume_handshake(t, len, true);

    /* CertificateRequest (raro en la web): se contesta sin certificado. */
    bool asked_cert = false;
    if ((err = next_handshake(t, &type, &body, &len)) != 0) goto out;
    if (type == HS_CERT_REQ) {
        asked_cert = true;
        consume_handshake(t, len, true);
        if ((err = next_handshake(t, &type, &body, &len)) != 0) goto out;
    }

    /* Certificate */
    if (type != HS_CERT) { err = TLS_EPROTO; goto out; }
    /* Los certificados se leen de una copia: el búfer del saludo se mueve
     * cuando llegan más mensajes, y la clave hace falta para CertificateVerify. */
    struct x509_cert *certs = kzalloc(sizeof(struct x509_cert) * MAX_CERTS);
    uint8_t *cert_msg = kzalloc(len > 0 ? len : 1);
    if (certs == NULL || cert_msg == NULL) {
        kfree(certs);
        kfree(cert_msg);
        err = TLS_ENOMEM;
        goto out;
    }
    memcpy(cert_msg, body, len);
    int count = 0;
    err = parse_certificates(cert_msg, len, certs, &count);
    if (err == TLS_ECERT) *cert_err = X509_EPARSE;
    if (err == 0) {
        int ce = x509_verify_chain(certs, count, roots, root_count, host, now);
        if (ce != X509_OK) {
            *cert_err = ce;
            err = TLS_ECERT;
            send_alert(t, (uint8_t)alert_for(ce));
        }
    }
    if (err != 0) {
        kfree(certs);
        kfree(cert_msg);
        goto out;
    }
    consume_handshake(t, len, true);

    /* CertificateVerify: el servidor prueba que tiene la clave del certificado. */
    if ((err = next_handshake(t, &type, &body, &len)) != 0 || type != HS_CV) {
        kfree(certs);
        kfree(cert_msg);
        if (err == 0) err = TLS_EPROTO;
        goto out;
    }
    {
        struct rd r = { body, len, false };
        uint16_t scheme = (uint16_t)take(&r, 2);
        struct rd sig = sub(&r, take(&r, 2));
        static const char ctx_str[] = "TLS 1.3, server CertificateVerify";
        uint8_t *signed_data = kzalloc(64 + sizeof(ctx_str) + 32);
        bool ok = false;
        if (!r.bad && r.len == 0 && signed_data != NULL) {
            memset(signed_data, 0x20, 64);
            memcpy(signed_data + 64, ctx_str, sizeof(ctx_str));   /* Con el 0 del final. */
            transcript_hash(t, signed_data + 64 + sizeof(ctx_str));
            ok = x509_verify_tls(&certs[0], scheme, signed_data, 64 + sizeof(ctx_str) + 32, sig.p, sig.len);
        }
        kfree(signed_data);
        kfree(certs);
        kfree(cert_msg);
        if (!ok) {
            send_alert(t, 51);   /* decrypt_error */
            err = TLS_ESIG;
            goto out;
        }
    }
    consume_handshake(t, len, true);

    /* Finished del servidor. */
    if ((err = next_handshake(t, &type, &body, &len)) != 0) goto out;
    if (type != HS_FINISHED || len != 32) { err = TLS_EPROTO; goto out; }
    expand_label(s_hs, "finished", NULL, 0, tmp, 32);
    transcript_hash(t, h);
    uint8_t want[32];
    hmac_sha256(tmp, 32, h, 32, want);
    if (!crypto_equal(want, body, 32)) {
        send_alert(t, 51);
        err = TLS_ESIG;
        goto out;
    }
    consume_handshake(t, len, true);
    if (t->hs_len != 0) { err = TLS_EPROTO; goto out; }

    /* Claves de la aplicación (con el resumen hasta el Finished del servidor). */
    uint8_t c_ap[32], s_ap[32];
    transcript_hash(t, h);
    expand_label(hs_secret, "derived", empty_hash, 32, derived, 32);
    hkdf_extract(derived, 32, zeros, 32, master);
    expand_label(master, "c ap traffic", h, 32, c_ap, 32);
    expand_label(master, "s ap traffic", h, 32, s_ap, 32);

    /* Lo nuestro: (compatibilidad) CCS, [Certificate vacío], Finished. */
    static const uint8_t ccs[] = { CT_CCS, 3, 3, 0, 1, 1 };
    if (t->io.write(t->io.ctx, ccs, sizeof(ccs)) < 0) { err = TLS_EIO; goto out; }
    set_keys(t, &t->wr, c_hs);
    if (asked_cert) {
        static const uint8_t empty_cert[] = { HS_CERT, 0, 0, 4, 0, 0, 0, 0 };
        sha256_update(&t->transcript, empty_cert, sizeof(empty_cert));
        if ((err = send_record(t, CT_HANDSHAKE, empty_cert, sizeof(empty_cert))) != 0) goto out;
    }
    uint8_t fin[4 + 32] = { HS_FINISHED, 0, 0, 32 };
    expand_label(c_hs, "finished", NULL, 0, tmp, 32);
    transcript_hash(t, h);
    hmac_sha256(tmp, 32, h, 32, fin + 4);
    if ((err = send_record(t, CT_HANDSHAKE, fin, sizeof(fin))) != 0) goto out;

    set_keys(t, &t->rd, s_ap);
    set_keys(t, &t->wr, c_ap);
    t->done = true;
    crypto_wipe(c_ap, 32);
    crypto_wipe(s_ap, 32);
    crypto_wipe(early, 32);
    crypto_wipe(derived, 32);
    err = 0;
out:
    crypto_wipe(priv, 32);
    crypto_wipe(shared, 32);
    crypto_wipe(hs_secret, 32);
    crypto_wipe(c_hs, 32);
    crypto_wipe(s_hs, 32);
    crypto_wipe(master, 32);
    crypto_wipe(tmp, 32);
    return err;
}

struct tls *tls_connect(const struct tls_io *io, const char *host, uint64_t now,
                        const struct x509_cert *roots, int root_count, int *err, int *cert_err) {
    *cert_err = X509_OK;
    struct tls *t = kzalloc(sizeof(*t));
    if (t == NULL) {
        *err = TLS_ENOMEM;
        return NULL;
    }
    t->io = *io;
    int e = handshake(t, host, now, roots, root_count, cert_err);
    if (e != 0) {
        crypto_wipe(t, sizeof(*t));
        kfree(t);
        *err = e;
        return NULL;
    }
    *err = 0;
    return t;
}

/* ---- Después del saludo ---- */

static void key_update(struct tls *t, struct dir *d) {
    uint8_t next[32];
    expand_label(d->secret, "traffic upd", NULL, 0, next, 32);
    set_keys(t, d, next);
    crypto_wipe(next, 32);
}

static int post_handshake(struct tls *t) {
    for (;;) {
        if (t->hs_len < 4) return 0;
        size_t n = (size_t)t->hs[1] << 16 | (size_t)t->hs[2] << 8 | t->hs[3];
        if (n > HS_MAX - 4) return TLS_EPROTO;
        if (t->hs_len < 4 + n) return 0;
        uint8_t type = t->hs[0];
        if (type == HS_KEY_UPDATE) {
            if (n != 1 || t->hs[4] > 1) return TLS_EPROTO;
            bool requested = t->hs[4] == 1;
            consume_handshake(t, n, false);
            if (t->hs_len != 0) return TLS_EPROTO;
            key_update(t, &t->rd);
            if (requested) {
                /* Mandar el aviso y cambiar la clave de salida, sin que otro hilo escriba en medio. */
                static const uint8_t ku[] = { HS_KEY_UPDATE, 0, 0, 1, 0 };
                if (t->io.lock != NULL) t->io.lock(t->io.ctx);
                int e = send_record_locked(t, CT_HANDSHAKE, ku, sizeof(ku));
                if (e == 0) key_update(t, &t->wr);
                if (t->io.unlock != NULL) t->io.unlock(t->io.ctx);
                if (e != 0) return TLS_EIO;
            }
        } else if (type == HS_NEW_TICKET) {
            consume_handshake(t, n, false);   /* MONE no guarda sesiones. */
        } else {
            return TLS_EPROTO;
        }
    }
}

int64_t tls_read(struct tls *t, void *buf, size_t len, uint32_t timeout_ms) {
    if (t->error) return t->error;
    for (;;) {
        if (t->app_len > 0) {
            size_t n = len < t->app_len ? len : t->app_len;
            memcpy(buf, t->app, n);
            t->app += n;
            t->app_len -= n;
            return (int64_t)n;
        }
        if (t->closed) return 0;
        const uint8_t *d;
        size_t n;
        int r = read_record(t, &d, &n, timeout_ms);
        if (r == TLS_ETIMEOUT) return TLS_ETIMEOUT;   /* Nada llegó todavía: se puede volver a probar. */
        if (r == 0) {
            t->error = TLS_ETRUNC;   /* Cortado sin aviso: lo recibido puede estar incompleto. */
            return t->error;
        }
        if (r < 0) {
            if (r == TLS_EMAC) send_alert(t, 20);   /* bad_record_mac */
            t->error = r;
            return r;
        }
        if (r == CT_APP) {
            if (t->hs_len != 0) { t->error = TLS_EPROTO; return t->error; }
            t->app = d;
            t->app_len = n;
        } else if (r == CT_HANDSHAKE) {
            if (n > HS_MAX - t->hs_len) { t->error = TLS_EPROTO; return t->error; }
            memcpy(t->hs + t->hs_len, d, n);
            t->hs_len += n;
            int e = post_handshake(t);
            if (e) { t->error = e; return e; }
        } else if (r == CT_ALERT) {
            if (n != 2) { t->error = TLS_EPROTO; return t->error; }
            if (d[1] == 0) {          /* close_notify */
                t->closed = true;
                return 0;
            }
            t->error = TLS_EALERT;
            return t->error;
        } else {
            t->error = TLS_EPROTO;
            return t->error;
        }
    }
}

int64_t tls_write(struct tls *t, const void *buf, size_t len) {
    if (t->error) return t->error;
    const uint8_t *p = buf;
    size_t done = 0;
    while (done < len) {
        size_t n = len - done < 16384 ? len - done : 16384;
        int e = send_record(t, CT_APP, p + done, n);
        if (e) {
            t->error = e;
            return e;
        }
        done += n;
    }
    return (int64_t)len;
}

void tls_close(struct tls *t) {
    if (t == NULL) return;
    if (!t->error) {
        uint8_t a[2] = { 1, 0 };   /* close_notify */
        send_record(t, CT_ALERT, a, 2);
    }
    aead_wipe(&t->rd.aead);
    aead_wipe(&t->wr.aead);
    crypto_wipe(t, sizeof(*t));
    kfree(t);
}

void *tls_io_ctx(const struct tls *t) {
    return t->io.ctx;
}

bool tls_pending(const struct tls *t) {
    return t->app_len > 0 || t->closed || t->error != 0;
}

const char *tls_cipher_name(const struct tls *t) {
    return t->kind == AEAD_CHACHA20_POLY1305 ? "TLS 1.3, ChaCha20-Poly1305" : "TLS 1.3, AES-128-GCM";
}

const char *tls_error_text(int err, int cert_err) {
    switch (err) {
    case TLS_ENOMEM:   return "no hay memoria";
    case TLS_EIO:      return "la conexion se corto durante el cifrado";
    case TLS_ETIMEOUT: return "el servidor no contesto a tiempo";
    case TLS_EPROTO:   return "el servidor mando algo que TLS no permite";
    case TLS_EOLD:     return "el servidor solo habla TLS 1.2 o anterior (MONE solo usa TLS 1.3, el seguro)";
    case TLS_EGROUP:   return "el servidor no acepta X25519 para acordar la clave";
    case TLS_ECERT:    return x509_error_text(cert_err);
    case TLS_ESIG:     return "la firma del servidor no cuadra (alguien puede estar haciendose pasar por el)";
    case TLS_EALERT:   return "el servidor rechazo la conexion segura";
    case TLS_EMAC:     return "llegaron datos alterados (alguien los cambio en el camino)";
    case TLS_ETRUNC:   return "la conexion se corto sin el aviso de cierre (puede faltar algo)";
    default:           return "error de TLS";
    }
}
