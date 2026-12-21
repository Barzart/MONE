/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Certificados X.509 (RFC 5280) para HTTPS.
 *
 * Lo que se revisa, de la hoja (el certificado del servidor) a la raíz:
 *  - que cada certificado esté firmado por el siguiente, y el último por
 *    una autoridad de la lista de confianza de MONE;
 *  - que todos estén vigentes (ni vencidos ni "del futuro");
 *  - que las autoridades intermedias de verdad sean autoridades (cA, uso
 *    de clave, largo de cadena, restricciones de nombres);
 *  - que el certificado sea para el sitio pedido (solo subjectAltName; el
 *    "CN" viejo no cuenta) y para servidores web (extendedKeyUsage);
 *  - que no haya extensiones "críticas" que MONE no entienda.
 * Firmas aceptadas: RSA de 2048 a 4096 bits y ECDSA P-256/P-384, con
 * SHA-256, SHA-384 o SHA-512. SHA-1 y MD5 se rechazan.
 *
 * El lector de DER revisa cada largo contra lo que queda: un certificado
 * mal hecho (o malicioso) no puede hacer leer fuera del búfer. */
#include "x509.h"

void *memcpy(void *dest, const void *src, size_t n);

/* ---- DER ---- */

bool der_get(struct der *in, uint8_t tag, struct der *content) {
    if (in->len < 2 || in->p[0] != tag) return false;
    size_t len = in->p[1], hdr = 2;
    if (len & 0x80) {
        size_t nb = len & 0x7f;
        if (nb == 0 || nb > 3 || in->len < 2 + nb) return false;
        len = 0;
        for (size_t i = 0; i < nb; i++) len = (len << 8) | in->p[2 + i];
        if (len < 0x80) return false;   /* DER: el largo más corto posible. */
        hdr = 2 + nb;
    }
    if (len > in->len - hdr) return false;
    content->p = in->p + hdr;
    content->len = len;
    in->p += hdr + len;
    in->len -= hdr + len;
    return true;
}

/* Como der_get, pero sin importar la etiqueta. */
static bool der_any(struct der *in, uint8_t *tag, struct der *content) {
    if (in->len < 1) return false;
    *tag = in->p[0];
    return der_get(in, *tag, content);
}

static bool der_eq(const struct der *a, const uint8_t *b, size_t blen) {
    if (a->len != blen) return false;
    for (size_t i = 0; i < blen; i++) {
        if (a->p[i] != b[i]) return false;
    }
    return true;
}

static bool der_same(const struct der *a, const struct der *b) {
    return der_eq(a, b->p, b->len);
}

/* OID */
static const uint8_t OID_RSA[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01 };
static const uint8_t OID_RSA_SHA256[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0b };
static const uint8_t OID_RSA_SHA384[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0c };
static const uint8_t OID_RSA_SHA512[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0d };
static const uint8_t OID_EC[] = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01 };
static const uint8_t OID_P256[] = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07 };
static const uint8_t OID_P384[] = { 0x2b, 0x81, 0x04, 0x00, 0x22 };
static const uint8_t OID_ECDSA_SHA256[] = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02 };
static const uint8_t OID_ECDSA_SHA384[] = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x03 };
static const uint8_t OID_ECDSA_SHA512[] = { 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x04 };
static const uint8_t OID_BC[] = { 0x55, 0x1d, 0x13 };
static const uint8_t OID_KU[] = { 0x55, 0x1d, 0x0f };
static const uint8_t OID_SAN[] = { 0x55, 0x1d, 0x11 };
static const uint8_t OID_EKU[] = { 0x55, 0x1d, 0x25 };
static const uint8_t OID_NC[] = { 0x55, 0x1d, 0x1e };
static const uint8_t OID_POLICIES[] = { 0x55, 0x1d, 0x20 };
static const uint8_t OID_AKI[] = { 0x55, 0x1d, 0x23 };
static const uint8_t OID_SKI[] = { 0x55, 0x1d, 0x0e };
static const uint8_t OID_SERVER_AUTH[] = { 0x2b, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03, 0x01 };
static const uint8_t OID_ANY_EKU[] = { 0x55, 0x1d, 0x25, 0x00 };

#define IS_OID(d, o) der_eq((d), (o), sizeof(o))

/* ---- Lectura ---- */

static bool digits(const uint8_t *p, int n, uint64_t *out) {
    uint64_t v = 0;
    for (int i = 0; i < n; i++) {
        if (p[i] < '0' || p[i] > '9') return false;
        v = v * 10 + (uint64_t)(p[i] - '0');
    }
    *out = v;
    return true;
}

static bool parse_time(struct der *in, uint64_t *out) {
    struct der t;
    uint64_t v;
    if (in->len > 0 && in->p[0] == 0x17) {            /* UTCTime: AAMMDDhhmmssZ */
        if (!der_get(in, 0x17, &t) || t.len != 13 || t.p[12] != 'Z' || !digits(t.p, 12, &v)) return false;
        uint64_t yy = v / 10000000000ull;
        v += (yy < 50 ? 20000000000000ull : 19000000000000ull);
    } else {                                           /* GeneralizedTime: AAAAMMDDhhmmssZ */
        if (!der_get(in, 0x18, &t) || t.len != 15 || t.p[14] != 'Z' || !digits(t.p, 14, &v)) return false;
    }
    *out = v;
    return true;
}

static bool parse_spki(struct der *in, struct x509_cert *c) {
    struct der spki, alg, oid, bits;
    if (!der_get(in, 0x30, &spki) || !der_get(&spki, 0x30, &alg) || !der_get(&alg, 0x06, &oid)) return false;
    if (!der_get(&spki, 0x03, &bits) || bits.len < 1 || bits.p[0] != 0) return false;
    bits.p++;
    bits.len--;
    if (IS_OID(&oid, OID_RSA)) {
        struct der key, seq;
        key = bits;
        if (!der_get(&key, 0x30, &seq) || !der_get(&seq, 0x02, &c->rsa_n) || !der_get(&seq, 0x02, &c->rsa_e)) return false;
        c->key = KEY_RSA;
    } else if (IS_OID(&oid, OID_EC)) {
        struct der curve;
        if (!der_get(&alg, 0x06, &curve)) return false;
        if (IS_OID(&curve, OID_P256)) c->key = KEY_EC256;
        else if (IS_OID(&curve, OID_P384)) c->key = KEY_EC384;
        else c->key = KEY_NONE;
        c->ec_point = bits;
    } else {
        c->key = KEY_NONE;   /* Otro tipo de clave: no sirve para firmar aquí. */
    }
    return true;
}

static bool parse_extensions(struct der *in, struct x509_cert *c) {
    struct der wrap, list;
    if (!der_get(in, 0xa3, &wrap) || !der_get(&wrap, 0x30, &list) || wrap.len != 0) return false;
    while (list.len > 0) {
        struct der ext, oid, val;
        bool critical = false;
        if (!der_get(&list, 0x30, &ext) || !der_get(&ext, 0x06, &oid)) return false;
        if (ext.len > 0 && ext.p[0] == 0x01) {
            struct der b;
            if (!der_get(&ext, 0x01, &b) || b.len != 1) return false;
            critical = b.p[0] != 0;
        }
        if (!der_get(&ext, 0x04, &val) || ext.len != 0) return false;
        if (IS_OID(&oid, OID_BC)) {
            struct der seq;
            if (c->has_bc || !der_get(&val, 0x30, &seq)) return false;
            c->has_bc = true;
            if (seq.len > 0 && seq.p[0] == 0x01) {
                struct der b;
                if (!der_get(&seq, 0x01, &b) || b.len != 1) return false;
                c->ca = b.p[0] != 0;
            }
            if (seq.len > 0) {
                struct der n;
                if (!der_get(&seq, 0x02, &n) || n.len < 1 || n.len > 2 || (n.p[0] & 0x80)) return false;
                c->path_len = n.len == 1 ? n.p[0] : (n.p[0] << 8 | n.p[1]);
            }
        } else if (IS_OID(&oid, OID_KU)) {
            struct der b;
            if (c->has_ku || !der_get(&val, 0x03, &b) || b.len < 1 || b.len > 3) return false;
            c->has_ku = true;
            c->ku = (uint16_t)((b.len > 1 ? b.p[1] << 8 : 0) | (b.len > 2 ? b.p[2] : 0));
        } else if (IS_OID(&oid, OID_EKU)) {
            struct der seq, o;
            if (c->has_eku || !der_get(&val, 0x30, &seq)) return false;
            c->has_eku = true;
            while (seq.len > 0) {
                if (!der_get(&seq, 0x06, &o)) return false;
                if (IS_OID(&o, OID_SERVER_AUTH) || IS_OID(&o, OID_ANY_EKU)) c->eku_server = true;
            }
        } else if (IS_OID(&oid, OID_SAN)) {
            if (c->has_san || !der_get(&val, 0x30, &c->san)) return false;
            c->has_san = true;
        } else if (IS_OID(&oid, OID_NC)) {
            if (c->has_nc || !der_get(&val, 0x30, &c->nc)) return false;
            c->has_nc = true;
        } else if (IS_OID(&oid, OID_POLICIES) || IS_OID(&oid, OID_AKI) || IS_OID(&oid, OID_SKI)) {
            /* Se pueden ignorar. */
        } else if (critical) {
            return false;   /* Crítica y desconocida: no se puede confiar en el certificado. */
        }
    }
    return true;
}

bool x509_parse(const uint8_t *data, size_t len, struct x509_cert *c) {
    for (size_t i = 0; i < sizeof(*c); i++) ((uint8_t *)c)[i] = 0;
    c->path_len = -1;
    struct der in = { data, len }, cert, tbs, sigalg2, sig;
    if (!der_get(&in, 0x30, &cert) || in.len != 0) return false;
    const uint8_t *tbs_start = cert.p;
    if (!der_get(&cert, 0x30, &tbs)) return false;
    c->tbs = tbs_start;
    c->tbs_len = (size_t)(cert.p - tbs_start);
    if (!der_get(&cert, 0x30, &c->sig_alg) || !der_get(&cert, 0x03, &sig) || cert.len != 0) return false;
    if (sig.len < 1 || sig.p[0] != 0) return false;
    c->sig.p = sig.p + 1;
    c->sig.len = sig.len - 1;

    c->version = 1;
    if (tbs.len > 0 && tbs.p[0] == 0xa0) {
        struct der v, n;
        if (!der_get(&tbs, 0xa0, &v) || !der_get(&v, 0x02, &n) || n.len != 1 || n.p[0] > 2) return false;
        c->version = n.p[0] + 1;
    }
    struct der serial, validity;
    if (!der_get(&tbs, 0x02, &serial) || !der_get(&tbs, 0x30, &sigalg2)) return false;
    if (!der_same(&sigalg2, &c->sig_alg)) return false;   /* Las dos copias deben coincidir. */
    if (!der_get(&tbs, 0x30, &c->issuer) || !der_get(&tbs, 0x30, &validity)) return false;
    if (!parse_time(&validity, &c->not_before) || !parse_time(&validity, &c->not_after) || validity.len != 0) return false;
    if (!der_get(&tbs, 0x30, &c->subject) || !parse_spki(&tbs, c)) return false;
    struct der skip;
    if (tbs.len > 0 && tbs.p[0] == 0x81 && !der_get(&tbs, 0x81, &skip)) return false;
    if (tbs.len > 0 && tbs.p[0] == 0x82 && !der_get(&tbs, 0x82, &skip)) return false;
    if (tbs.len > 0) {
        if (c->version != 3 || !parse_extensions(&tbs, c)) return false;
    }
    return tbs.len == 0;
}

/* ---- Firmas ---- */

static bool ecdsa_der(enum ec_curve curve, const struct der *point, const uint8_t *digest, size_t dlen,
                      const uint8_t *sig, size_t sig_len) {
    struct der in = { sig, sig_len }, seq, r, s;
    if (!der_get(&in, 0x30, &seq) || in.len != 0) return false;
    if (!der_get(&seq, 0x02, &r) || !der_get(&seq, 0x02, &s) || seq.len != 0) return false;
    return ecdsa_verify(curve, point->p, point->len, digest, dlen, r.p, r.len, s.p, s.len);
}

/* ¿La firma de child la hizo la clave de issuer? */
static int check_signature(const struct x509_cert *issuer, const struct x509_cert *child) {
    struct der a = child->sig_alg, oid;
    if (!der_get(&a, 0x06, &oid)) return X509_EPARSE;
    enum hash_alg h;
    bool rsa;
    if (IS_OID(&oid, OID_RSA_SHA256)) { h = HASH_SHA256; rsa = true; }
    else if (IS_OID(&oid, OID_RSA_SHA384)) { h = HASH_SHA384; rsa = true; }
    else if (IS_OID(&oid, OID_RSA_SHA512)) { h = HASH_SHA512; rsa = true; }
    else if (IS_OID(&oid, OID_ECDSA_SHA256)) { h = HASH_SHA256; rsa = false; }
    else if (IS_OID(&oid, OID_ECDSA_SHA384)) { h = HASH_SHA384; rsa = false; }
    else if (IS_OID(&oid, OID_ECDSA_SHA512)) { h = HASH_SHA512; rsa = false; }
    else return X509_EWEAK;
    uint8_t digest[64];
    hash_data(h, child->tbs, child->tbs_len, digest);
    bool ok;
    if (rsa) {
        if (issuer->key != KEY_RSA) return X509_EUNTRUSTED;
        struct rsa_key k = { issuer->rsa_n.p, issuer->rsa_n.len, issuer->rsa_e.p, issuer->rsa_e.len };
        if (rsa_bits(&k) < 2048 || rsa_bits(&k) > 4096) return X509_EWEAK;
        ok = rsa_verify_pkcs1(&k, h, digest, child->sig.p, child->sig.len);
    } else {
        if (issuer->key != KEY_EC256 && issuer->key != KEY_EC384) return X509_EUNTRUSTED;
        ok = ecdsa_der(issuer->key == KEY_EC256 ? EC_P256 : EC_P384, &issuer->ec_point, digest, hash_len(h),
                       child->sig.p, child->sig.len);
    }
    return ok ? X509_OK : X509_EUNTRUSTED;
}

bool x509_verify_tls(const struct x509_cert *c, uint16_t scheme, const uint8_t *msg, size_t len,
                     const uint8_t *sig, size_t sig_len) {
    uint8_t digest[64];
    switch (scheme) {
    case 0x0403:   /* ecdsa_secp256r1_sha256 */
    case 0x0503:   /* ecdsa_secp384r1_sha384 */
        if (c->key != (scheme == 0x0403 ? KEY_EC256 : KEY_EC384)) return false;
        hash_data(scheme == 0x0403 ? HASH_SHA256 : HASH_SHA384, msg, len, digest);
        return ecdsa_der(scheme == 0x0403 ? EC_P256 : EC_P384, &c->ec_point, digest,
                         scheme == 0x0403 ? 32 : 48, sig, sig_len);
    case 0x0804:   /* rsa_pss_rsae_sha256/384/512 */
    case 0x0805:
    case 0x0806: {
        if (c->key != KEY_RSA) return false;
        enum hash_alg h = scheme == 0x0804 ? HASH_SHA256 : scheme == 0x0805 ? HASH_SHA384 : HASH_SHA512;
        struct rsa_key k = { c->rsa_n.p, c->rsa_n.len, c->rsa_e.p, c->rsa_e.len };
        hash_data(h, msg, len, digest);
        return rsa_verify_pss(&k, h, digest, sig, sig_len);
    }
    default:
        return false;   /* TLS 1.3 no permite RSA PKCS #1 v1.5 aquí. */
    }
}

/* ---- Nombres ---- */

static char lower(char c) {
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

static bool parse_ipv4(const char *s, uint8_t ip[4]) {
    for (int i = 0; i < 4; i++) {
        int v = 0, n = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10 + (*s++ - '0');
            if (++n > 3 || v > 255) return false;
        }
        if (n == 0) return false;
        ip[i] = (uint8_t)v;
        if (i < 3 && *s++ != '.') return false;
    }
    return *s == '\0';
}

static size_t str_len(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

/* ¿name (del certificado) sirve para host? Comodín solo a la izquierda:
 * "*.ejemplo.com" vale para "a.ejemplo.com", no para "ejemplo.com" ni
 * "a.b.ejemplo.com". */
static bool dns_match(const struct der *name, const char *host) {
    const uint8_t *p = name->p;
    size_t len = name->len;
    size_t hlen = str_len(host);
    if (len == 0) return false;
    for (size_t i = 0; i < len; i++) {
        if (p[i] < 0x21 || p[i] > 0x7e) return false;
    }
    if (len >= 2 && p[0] == '*' && p[1] == '.') {
        /* Al menos dos etiquetas después del comodín ("*.com" no vale). */
        size_t dots = 0;
        for (size_t i = 2; i < len; i++) dots += p[i] == '.';
        if (dots == 0) return false;
        const char *dot = host;
        while (*dot && *dot != '.') dot++;
        if (*dot == '\0' || dot == host) return false;
        size_t rest = hlen - (size_t)(dot - host);
        if (rest != len - 1) return false;
        for (size_t i = 0; i < rest; i++) {
            if (lower(dot[i]) != lower((char)p[1 + i])) return false;
        }
        return true;
    }
    if (len != hlen) return false;
    for (size_t i = 0; i < len; i++) {
        if (lower(host[i]) != lower((char)p[i])) return false;
    }
    return true;
}

static bool host_matches(const struct x509_cert *c, const char *host) {
    if (!c->has_san) return false;
    uint8_t ip[4];
    bool is_ip = parse_ipv4(host, ip);
    struct der list = c->san, name;
    uint8_t tag;
    while (list.len > 0) {
        if (!der_any(&list, &tag, &name)) return false;
        if (!is_ip && tag == 0x82 && dns_match(&name, host)) return true;
        if (is_ip && tag == 0x87 && der_eq(&name, ip, 4)) return true;
    }
    return false;
}

/* ¿host cae bajo la restricción de nombre base? ("ejemplo.com" o ".ejemplo.com") */
static bool dns_within(const char *host, const struct der *base) {
    size_t hlen = str_len(host), blen = base->len;
    if (blen == 0) return true;
    const uint8_t *b = base->p;
    if (b[0] == '.') {
        if (hlen <= blen) return false;
    } else if (hlen != blen) {
        if (hlen <= blen || host[hlen - blen - 1] != '.') return false;
    }
    for (size_t i = 0; i < blen; i++) {
        if (lower(host[hlen - blen + i]) != lower((char)b[i])) return false;
    }
    return true;
}

static bool ip_within(const uint8_t ip[4], const struct der *base) {
    if (base->len != 8) return false;
    for (int i = 0; i < 4; i++) {
        if ((ip[i] & base->p[4 + i]) != (base->p[i] & base->p[4 + i])) return false;
    }
    return true;
}

/* Restricciones de nombres de una autoridad, aplicadas al nombre pedido. */
static bool nc_allows(const struct x509_cert *ca, const char *host) {
    uint8_t ip[4];
    bool is_ip = parse_ipv4(host, ip);
    uint8_t want = is_ip ? 0x87 : 0x82;
    struct der nc = ca->nc;
    while (nc.len > 0) {
        uint8_t kind;
        struct der subtrees;
        if (!der_any(&nc, &kind, &subtrees)) return false;
        if (kind != 0xa0 && kind != 0xa1) return false;
        bool any_of_type = false, matched = false;
        while (subtrees.len > 0) {
            struct der st, name;
            uint8_t tag;
            if (!der_get(&subtrees, 0x30, &st) || !der_any(&st, &tag, &name)) return false;
            if (tag != want) continue;
            any_of_type = true;
            if (is_ip ? ip_within(ip, &name) : dns_within(host, &name)) matched = true;
        }
        if (kind == 0xa0 && any_of_type && !matched) return false;   /* No está entre los permitidos. */
        if (kind == 0xa1 && matched) return false;                   /* Está entre los prohibidos. */
    }
    return true;
}

/* ---- Cadena ---- */

static int check_time(const struct x509_cert *c, uint64_t now) {
    if (now < c->not_before) return X509_ENOTYET;
    if (now > c->not_after) return X509_EEXPIRED;
    return X509_OK;
}

/* ¿Puede issuer firmar certificados, con below autoridades intermedias debajo? */
static int check_ca(const struct x509_cert *issuer, int below, bool is_root, const char *host) {
    if (!is_root || issuer->has_bc) {
        if (!issuer->has_bc || !issuer->ca) return X509_ECONSTRAINT;
    }
    if (issuer->has_ku && !(issuer->ku & KU_KEY_CERT_SIGN)) return X509_ECONSTRAINT;
    if (issuer->path_len >= 0 && below > issuer->path_len) return X509_ECONSTRAINT;
    if (issuer->has_eku && !issuer->eku_server) return X509_ECONSTRAINT;
    if (issuer->has_nc && !nc_allows(issuer, host)) return X509_ECONSTRAINT;
    return X509_OK;
}

#define MAX_DEPTH 8

int x509_verify_chain(const struct x509_cert *certs, int count, const struct x509_cert *roots, int root_count,
                      const char *host, uint64_t now) {
    if (count < 1) return X509_EPARSE;
    if (root_count < 1) return X509_ENOROOTS;
    const struct x509_cert *leaf = &certs[0];
    int err = check_time(leaf, now);
    if (err) return err;
    if (!host_matches(leaf, host)) return X509_ENAME;
    if (leaf->has_eku && !leaf->eku_server) return X509_ECONSTRAINT;
    if (leaf->has_ku && !(leaf->ku & KU_DIGITAL_SIGNATURE)) return X509_ECONSTRAINT;
    if (leaf->key == KEY_NONE) return X509_EWEAK;

    const struct x509_cert *cur = leaf;
    bool used[MAX_DEPTH + 1] = { false };
    int worst = X509_EUNTRUSTED;
    for (int depth = 0; depth < MAX_DEPTH; depth++) {
        /* ¿Lo firmó directamente una autoridad de confianza? */
        for (int i = 0; i < root_count; i++) {
            const struct x509_cert *r = &roots[i];
            if (!der_same(&r->subject, &cur->issuer)) continue;
            int e = check_time(r, now);
            if (e == X509_OK) e = check_ca(r, depth, true, host);
            if (e == X509_OK) e = check_signature(r, cur);
            if (e == X509_OK) return X509_OK;
            if (e != X509_EUNTRUSTED) worst = e;
        }
        /* Si no, buscar la autoridad intermedia entre lo que mandó el servidor. */
        const struct x509_cert *next = NULL;
        for (int i = 1; i < count && i <= MAX_DEPTH; i++) {
            const struct x509_cert *c = &certs[i];
            if (used[i] || !der_same(&c->subject, &cur->issuer)) continue;
            int e = check_time(c, now);
            if (e == X509_OK) e = check_ca(c, depth, false, host);
            if (e == X509_OK) e = check_signature(c, cur);
            if (e == X509_OK) {
                used[i] = true;
                next = c;
                break;
            }
            if (e != X509_EUNTRUSTED) worst = e;
        }
        if (next == NULL) return worst;
        cur = next;
    }
    return X509_EUNTRUSTED;
}

const char *x509_error_text(int err) {
    switch (err) {
    case X509_OK:          return "correcto";
    case X509_EPARSE:      return "el certificado del servidor esta mal formado";
    case X509_EEXPIRED:    return "el certificado del servidor esta vencido";
    case X509_ENOTYET:     return "el certificado del servidor todavia no vale (o el reloj de la PC esta mal)";
    case X509_ENAME:       return "el certificado es de otro sitio, no del que pediste";
    case X509_EUNTRUSTED:  return "el certificado no lo firmo ninguna autoridad de confianza";
    case X509_EWEAK:       return "el certificado usa una firma insegura o que MONE no conoce";
    case X509_ECONSTRAINT: return "una autoridad de la cadena no tenia permiso para firmar ese certificado";
    case X509_ENOROOTS:    return "MONE no tiene la lista de autoridades de confianza (/sistema/certificados)";
    default:               return "error del certificado";
    }
}
