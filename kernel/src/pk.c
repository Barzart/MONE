/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Firmas de clave pública para TLS y certificados: RSA y ECDSA.
 *
 * Números grandes de partes de 32 bits con multiplicación de Montgomery.
 * Todo lo que se calcula aquí es público (claves y firmas de los
 * servidores), así que no hace falta que el tiempo sea constante. Las
 * claves RSA deben tener entre 2048 y 4096 bits. Lo grande va en memoria
 * pedida (no en la pila del kernel), así varios hilos pueden revisar firmas
 * a la vez. */
#include "pk.h"
#include "crypto.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);
void *kzalloc(size_t size);
void kfree(void *p);

#define BN_MAX 130   /* 4096 bits + margen. */

typedef uint32_t bn[BN_MAX];

struct mont {
    int n;            /* Partes del módulo. */
    bn m;
    uint32_t minv;    /* -m^-1 mod 2^32 */
    bn r2;            /* R^2 mod m */
    bn one;           /* R mod m (el 1 en forma Montgomery) */
};

size_t hash_len(enum hash_alg h) {
    return h == HASH_SHA256 ? SHA256_SIZE : h == HASH_SHA384 ? SHA384_SIZE : SHA512_SIZE;
}

void hash_data(enum hash_alg h, const void *data, size_t len, uint8_t *out) {
    if (h == HASH_SHA256) sha256(data, len, out);
    else if (h == HASH_SHA384) sha384(data, len, out);
    else sha512(data, len, out);
}

/* ---- Números grandes ---- */

static void bn_zero(uint32_t *a, int n) {
    for (int i = 0; i < n; i++) a[i] = 0;
}

/* Bytes big endian -> n partes. Falla si no cabe. */
static bool bn_read(uint32_t *a, int n, const uint8_t *p, size_t len) {
    while (len > 0 && *p == 0) { p++; len--; }
    if (len > (size_t)n * 4) return false;
    bn_zero(a, n);
    for (size_t i = 0; i < len; i++) {
        size_t bit = (len - 1 - i) * 8;
        a[bit / 32] |= (uint32_t)p[i] << (bit % 32);
    }
    return true;
}

static void bn_write(uint8_t *p, size_t len, const uint32_t *a, int n) {
    for (size_t i = 0; i < len; i++) {
        size_t bit = (len - 1 - i) * 8;
        p[i] = bit / 32 < (size_t)n ? (uint8_t)(a[bit / 32] >> (bit % 32)) : 0;
    }
}

static int bn_cmp(const uint32_t *a, const uint32_t *b, int n) {
    for (int i = n - 1; i >= 0; i--) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

static bool bn_is_zero(const uint32_t *a, int n) {
    uint32_t x = 0;
    for (int i = 0; i < n; i++) x |= a[i];
    return x == 0;
}

static uint32_t bn_sub(uint32_t *r, const uint32_t *a, const uint32_t *b, int n) {
    uint64_t borrow = 0;
    for (int i = 0; i < n; i++) {
        uint64_t d = (uint64_t)a[i] - b[i] - borrow;
        r[i] = (uint32_t)d;
        borrow = (d >> 32) & 1;
    }
    return (uint32_t)borrow;
}

static uint32_t bn_add(uint32_t *r, const uint32_t *a, const uint32_t *b, int n) {
    uint64_t carry = 0;
    for (int i = 0; i < n; i++) {
        uint64_t s = (uint64_t)a[i] + b[i] + carry;
        r[i] = (uint32_t)s;
        carry = s >> 32;
    }
    return (uint32_t)carry;
}

/* r = a + b mod m (a, b < m). */
static void mod_add(const struct mont *M, uint32_t *r, const uint32_t *a, const uint32_t *b) {
    uint32_t c = bn_add(r, a, b, M->n);
    if (c || bn_cmp(r, M->m, M->n) >= 0) bn_sub(r, r, M->m, M->n);
}

static void mod_sub(const struct mont *M, uint32_t *r, const uint32_t *a, const uint32_t *b) {
    if (bn_sub(r, a, b, M->n)) bn_add(r, r, M->m, M->n);
}

static void mont_mul(const struct mont *M, uint32_t *out, const uint32_t *a, const uint32_t *b) {
    int n = M->n;
    uint32_t t[BN_MAX + 2];
    for (int i = 0; i < n + 2; i++) t[i] = 0;
    for (int i = 0; i < n; i++) {
        uint64_t c = 0;
        for (int j = 0; j < n; j++) {
            uint64_t v = (uint64_t)t[j] + (uint64_t)a[j] * b[i] + c;
            t[j] = (uint32_t)v;
            c = v >> 32;
        }
        uint64_t v = (uint64_t)t[n] + c;
        t[n] = (uint32_t)v;
        t[n + 1] = (uint32_t)(v >> 32);
        uint32_t m = t[0] * M->minv;
        v = (uint64_t)t[0] + (uint64_t)m * M->m[0];
        c = v >> 32;
        for (int j = 1; j < n; j++) {
            v = (uint64_t)t[j] + (uint64_t)m * M->m[j] + c;
            t[j - 1] = (uint32_t)v;
            c = v >> 32;
        }
        v = (uint64_t)t[n] + c;
        t[n - 1] = (uint32_t)v;
        t[n] = t[n + 1] + (uint32_t)(v >> 32);
    }
    if (t[n] != 0 || bn_cmp(t, M->m, n) >= 0) bn_sub(t, t, M->m, n);
    for (int i = 0; i < n; i++) out[i] = t[i];
}

/* Prepara el módulo (impar, mayor que 1). */
static bool mont_setup(struct mont *M, const uint8_t *mod, size_t len) {
    while (len > 0 && *mod == 0) { mod++; len--; }
    int n = (int)((len + 3) / 4);
    if (n == 0 || n > BN_MAX - 1) return false;
    M->n = n;
    if (!bn_read(M->m, n, mod, len) || (M->m[0] & 1) == 0) return false;
    uint32_t inv = 1;
    for (int i = 0; i < 5; i++) inv *= 2 - M->m[0] * inv;
    M->minv = -inv;
    /* r2 = 2^(64n) mod m, doblando desde 1. */
    bn x;
    bn_zero(x, n);
    x[0] = 1;
    for (int i = 0; i < 64 * n; i++) {
        uint32_t carry = x[n - 1] >> 31;
        for (int j = n - 1; j > 0; j--) x[j] = (x[j] << 1) | (x[j - 1] >> 31);
        x[0] <<= 1;
        if (carry || bn_cmp(x, M->m, n) >= 0) bn_sub(x, x, M->m, n);
        if (i == 32 * n - 1) memcpy(M->one, x, sizeof(uint32_t) * n);
    }
    memcpy(M->r2, x, sizeof(uint32_t) * n);
    return true;
}

static void to_mont(const struct mont *M, uint32_t *out, const uint32_t *a) {
    mont_mul(M, out, a, M->r2);
}

static void from_mont(const struct mont *M, uint32_t *out, const uint32_t *a) {
    bn one;
    bn_zero(one, M->n);
    one[0] = 1;
    mont_mul(M, out, a, one);
}

/* out = base^exp (base y out en forma Montgomery; exp en bytes big endian). */
static void mont_pow(const struct mont *M, uint32_t *out, const uint32_t *base, const uint8_t *exp, size_t exp_len) {
    bn r;
    memcpy(r, M->one, sizeof(uint32_t) * M->n);
    for (size_t i = 0; i < exp_len; i++) {
        for (int b = 7; b >= 0; b--) {
            mont_mul(M, r, r, r);
            if ((exp[i] >> b) & 1) mont_mul(M, r, r, base);
        }
    }
    memcpy(out, r, sizeof(uint32_t) * M->n);
}

/* ---- RSA ---- */

size_t rsa_bits(const struct rsa_key *k) {
    const uint8_t *p = k->n;
    size_t len = k->n_len;
    while (len > 0 && *p == 0) { p++; len--; }
    if (len == 0) return 0;
    size_t bits = len * 8;
    for (uint8_t top = p[0]; (top & 0x80) == 0; top <<= 1) bits--;
    return bits;
}

/* em = sig^e mod n, en k bytes (el largo del módulo). */
struct rsa_work {
    struct mont M;
    uint8_t em[512], want[512], db[512];
};

static bool rsa_public(struct mont *M, const struct rsa_key *k, const uint8_t *sig, size_t sig_len,
                       uint8_t *em, size_t *em_len) {
    size_t bits = rsa_bits(k);
    if (bits < 2048 || bits > 4096) return false;
    size_t klen = (bits + 7) / 8;
    if (sig_len != klen) return false;
    /* Exponente: impar, mayor que 1, hasta 32 bits. */
    const uint8_t *e = k->e;
    size_t elen = k->e_len;
    while (elen > 0 && *e == 0) { e++; elen--; }
    if (elen == 0 || elen > 4 || (e[elen - 1] & 1) == 0 || (elen == 1 && e[0] == 1)) return false;
    if (!mont_setup(M, k->n, k->n_len)) return false;
    bn s, sm, r;
    if (!bn_read(s, M->n, sig, sig_len) || bn_cmp(s, M->m, M->n) >= 0) return false;
    to_mont(M, sm, s);
    mont_pow(M, r, sm, e, elen);
    from_mont(M, r, r);
    bn_write(em, klen, r, M->n);
    *em_len = klen;
    return true;
}

static const uint8_t prefix256[] = { 0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20 };
static const uint8_t prefix384[] = { 0x30, 0x41, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x02, 0x05, 0x00, 0x04, 0x30 };
static const uint8_t prefix512[] = { 0x30, 0x51, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x03, 0x05, 0x00, 0x04, 0x40 };

bool rsa_verify_pkcs1(const struct rsa_key *k, enum hash_alg h, const uint8_t *digest,
                      const uint8_t *sig, size_t sig_len) {
    struct rsa_work *w = kzalloc(sizeof(*w));
    if (w == NULL) return false;
    uint8_t *em = w->em, *want = w->want;
    size_t klen;
    bool ok = false;
    if (!rsa_public(&w->M, k, sig, sig_len, em, &klen)) goto out;
    const uint8_t *prefix = h == HASH_SHA256 ? prefix256 : h == HASH_SHA384 ? prefix384 : prefix512;
    size_t plen = sizeof(prefix256);   /* Los tres miden lo mismo. */
    size_t hlen = hash_len(h);
    if (klen < plen + hlen + 11) goto out;
    /* Se arma lo esperado y se compara entero (sin interpretar la firma). */
    want[0] = 0;
    want[1] = 1;
    size_t ps = klen - plen - hlen - 3;
    memset(want + 2, 0xff, ps);
    want[2 + ps] = 0;
    memcpy(want + 3 + ps, prefix, plen);
    memcpy(want + 3 + ps + plen, digest, hlen);
    ok = crypto_equal(em, want, klen);
out:
    kfree(w);
    return ok;
}

static void mgf1_xor(enum hash_alg h, const uint8_t *seed, size_t seed_len, uint8_t *out, size_t len) {
    uint8_t buf[SHA512_SIZE + 4], d[SHA512_SIZE];
    size_t hlen = hash_len(h);
    memcpy(buf, seed, seed_len);
    for (uint32_t c = 0; len > 0; c++) {
        buf[seed_len] = (uint8_t)(c >> 24);
        buf[seed_len + 1] = (uint8_t)(c >> 16);
        buf[seed_len + 2] = (uint8_t)(c >> 8);
        buf[seed_len + 3] = (uint8_t)c;
        hash_data(h, buf, seed_len + 4, d);
        size_t n = len < hlen ? len : hlen;
        for (size_t i = 0; i < n; i++) out[i] ^= d[i];
        out += n;
        len -= n;
    }
}

static bool pss_check(struct rsa_work *w, const struct rsa_key *k, enum hash_alg h, const uint8_t *digest,
                      const uint8_t *sig, size_t sig_len);

bool rsa_verify_pss(const struct rsa_key *k, enum hash_alg h, const uint8_t *digest,
                    const uint8_t *sig, size_t sig_len) {
    struct rsa_work *w = kzalloc(sizeof(*w));
    if (w == NULL) return false;
    bool ok = pss_check(w, k, h, digest, sig, sig_len);
    kfree(w);
    return ok;
}

static bool pss_check(struct rsa_work *w, const struct rsa_key *k, enum hash_alg h, const uint8_t *digest,
                      const uint8_t *sig, size_t sig_len) {
    uint8_t *em_full = w->em;
    size_t klen;
    if (!rsa_public(&w->M, k, sig, sig_len, em_full, &klen)) return false;
    size_t mod_bits = rsa_bits(k);
    size_t em_bits = mod_bits - 1;
    size_t em_len = (em_bits + 7) / 8;
    const uint8_t *em = em_full + (klen - em_len);
    if (klen > em_len && em_full[0] != 0) return false;
    /* La sal puede medir cualquier cosa (RFC 8446 pide el largo del resumen,
     * pero no todos los servidores lo cumplen): se averigua por el 01 que la
     * separa de los ceros. Eso no debilita la firma. */
    size_t hlen = hash_len(h);
    if (em_len < hlen + 2 || em[em_len - 1] != 0xbc) return false;
    size_t db_len = em_len - hlen - 1;
    uint8_t top_mask = (uint8_t)(0xff >> (8 * em_len - em_bits));
    if (em[0] & ~top_mask) return false;
    uint8_t *db = w->db;
    memcpy(db, em, db_len);
    mgf1_xor(h, em + db_len, hlen, db, db_len);
    db[0] &= top_mask;
    size_t ps = 0;
    while (ps < db_len && db[ps] == 0) ps++;
    if (ps == db_len || db[ps] != 1) return false;
    size_t slen = db_len - ps - 1;
    /* M' = 8 ceros || resumen || sal, con su propio resumen. */
    struct sha512 s5;
    struct sha256 s2;
    static const uint8_t zeros[8];
    uint8_t hh[SHA512_SIZE];
    if (h == HASH_SHA256) {
        sha256_init(&s2);
        sha256_update(&s2, zeros, 8);
        sha256_update(&s2, digest, hlen);
        sha256_update(&s2, db + ps + 1, slen);
        sha256_final(&s2, hh);
    } else {
        if (h == HASH_SHA384) sha384_init(&s5); else sha512_init(&s5);
        sha512_update(&s5, zeros, 8);
        sha512_update(&s5, digest, hlen);
        sha512_update(&s5, db + ps + 1, slen);
        sha512_final(&s5, hh);
    }
    return crypto_equal(hh, em + db_len, hlen);
}

/* ---- ECDSA (P-256 y P-384, a = -3) ---- */

struct curve {
    int bytes;
    uint8_t p[48], n[48], b[48], gx[48], gy[48];
};

static const struct curve p256 = {
    32,
    { 0xff,0xff,0xff,0xff,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
      0x00,0x00,0x00,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff },
    { 0xff,0xff,0xff,0xff,0x00,0x00,0x00,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
      0xbc,0xe6,0xfa,0xad,0xa7,0x17,0x9e,0x84,0xf3,0xb9,0xca,0xc2,0xfc,0x63,0x25,0x51 },
    { 0x5a,0xc6,0x35,0xd8,0xaa,0x3a,0x93,0xe7,0xb3,0xeb,0xbd,0x55,0x76,0x98,0x86,0xbc,
      0x65,0x1d,0x06,0xb0,0xcc,0x53,0xb0,0xf6,0x3b,0xce,0x3c,0x3e,0x27,0xd2,0x60,0x4b },
    { 0x6b,0x17,0xd1,0xf2,0xe1,0x2c,0x42,0x47,0xf8,0xbc,0xe6,0xe5,0x63,0xa4,0x40,0xf2,
      0x77,0x03,0x7d,0x81,0x2d,0xeb,0x33,0xa0,0xf4,0xa1,0x39,0x45,0xd8,0x98,0xc2,0x96 },
    { 0x4f,0xe3,0x42,0xe2,0xfe,0x1a,0x7f,0x9b,0x8e,0xe7,0xeb,0x4a,0x7c,0x0f,0x9e,0x16,
      0x2b,0xce,0x33,0x57,0x6b,0x31,0x5e,0xce,0xcb,0xb6,0x40,0x68,0x37,0xbf,0x51,0xf5 },
};

static const struct curve p384 = {
    48,
    { 0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
      0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xfe,
      0xff,0xff,0xff,0xff,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xff,0xff,0xff,0xff },
    { 0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
      0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xc7,0x63,0x4d,0x81,0xf4,0x37,0x2d,0xdf,
      0x58,0x1a,0x0d,0xb2,0x48,0xb0,0xa7,0x7a,0xec,0xec,0x19,0x6a,0xcc,0xc5,0x29,0x73 },
    { 0xb3,0x31,0x2f,0xa7,0xe2,0x3e,0xe7,0xe4,0x98,0x8e,0x05,0x6b,0xe3,0xf8,0x2d,0x19,
      0x18,0x1d,0x9c,0x6e,0xfe,0x81,0x41,0x12,0x03,0x14,0x08,0x8f,0x50,0x13,0x87,0x5a,
      0xc6,0x56,0x39,0x8d,0x8a,0x2e,0xd1,0x9d,0x2a,0x85,0xc8,0xed,0xd3,0xec,0x2a,0xef },
    { 0xaa,0x87,0xca,0x22,0xbe,0x8b,0x05,0x37,0x8e,0xb1,0xc7,0x1e,0xf3,0x20,0xad,0x74,
      0x6e,0x1d,0x3b,0x62,0x8b,0xa7,0x9b,0x98,0x59,0xf7,0x41,0xe0,0x82,0x54,0x2a,0x38,
      0x55,0x02,0xf2,0x5d,0xbf,0x55,0x29,0x6c,0x3a,0x54,0x5e,0x38,0x72,0x76,0x0a,0xb7 },
    { 0x36,0x17,0xde,0x4a,0x96,0x26,0x2c,0x6f,0x5d,0x9e,0x98,0xbf,0x92,0x92,0xdc,0x29,
      0xf8,0xf4,0x1d,0xbd,0x28,0x9a,0x14,0x7c,0xe9,0xda,0x31,0x13,0xb5,0xf0,0xb8,0xc0,
      0x0a,0x60,0xb1,0xce,0x1d,0x7e,0x81,0x9d,0x7a,0x43,0x1d,0x7c,0x90,0xea,0x0e,0x5f },
};

#define EC_LIMBS 12

struct pt { uint32_t x[EC_LIMBS], y[EC_LIMBS], z[EC_LIMBS]; };   /* Jacobianas; z = 0: infinito. */

static void fcopy(uint32_t *d, const uint32_t *s, int n) {
    for (int i = 0; i < n; i++) d[i] = s[i];
}

static void pt_double(const struct mont *F, struct pt *r, const struct pt *a) {
    int n = F->n;
    if (bn_is_zero(a->z, n) || bn_is_zero(a->y, n)) {
        bn_zero(r->z, n);
        return;
    }
    uint32_t delta[EC_LIMBS], gamma[EC_LIMBS], beta[EC_LIMBS], alpha[EC_LIMBS], t1[EC_LIMBS], t2[EC_LIMBS];
    uint32_t x3[EC_LIMBS], y3[EC_LIMBS], z3[EC_LIMBS];
    mont_mul(F, delta, a->z, a->z);
    mont_mul(F, gamma, a->y, a->y);
    mont_mul(F, beta, a->x, gamma);
    mod_sub(F, t1, a->x, delta);
    mod_add(F, t2, a->x, delta);
    mont_mul(F, alpha, t1, t2);
    mod_add(F, t1, alpha, alpha);
    mod_add(F, alpha, t1, alpha);           /* alpha = 3(x-d)(x+d) */
    mont_mul(F, x3, alpha, alpha);
    mod_add(F, t1, beta, beta);             /* 2b */
    mod_add(F, t1, t1, t1);                 /* 4b */
    mod_add(F, t2, t1, t1);                 /* 8b */
    mod_sub(F, x3, x3, t2);
    mod_add(F, z3, a->y, a->z);
    mont_mul(F, z3, z3, z3);
    mod_sub(F, z3, z3, gamma);
    mod_sub(F, z3, z3, delta);
    mod_sub(F, t1, t1, x3);                 /* 4b - x3 */
    mont_mul(F, y3, alpha, t1);
    mont_mul(F, t2, gamma, gamma);
    mod_add(F, t2, t2, t2);
    mod_add(F, t2, t2, t2);
    mod_add(F, t2, t2, t2);                 /* 8 gamma^2 */
    mod_sub(F, y3, y3, t2);
    fcopy(r->x, x3, n);
    fcopy(r->y, y3, n);
    fcopy(r->z, z3, n);
}

static void pt_add(const struct mont *F, struct pt *r, const struct pt *a, const struct pt *b) {
    int n = F->n;
    if (bn_is_zero(a->z, n)) { *r = *b; return; }
    if (bn_is_zero(b->z, n)) { *r = *a; return; }
    uint32_t z1z1[EC_LIMBS], z2z2[EC_LIMBS], u1[EC_LIMBS], u2[EC_LIMBS], s1[EC_LIMBS], s2[EC_LIMBS];
    uint32_t h[EC_LIMBS], rr[EC_LIMBS], h2[EC_LIMBS], h3[EC_LIMBS], u1h2[EC_LIMBS], t[EC_LIMBS];
    uint32_t x3[EC_LIMBS], y3[EC_LIMBS], z3[EC_LIMBS];
    mont_mul(F, z1z1, a->z, a->z);
    mont_mul(F, z2z2, b->z, b->z);
    mont_mul(F, u1, a->x, z2z2);
    mont_mul(F, u2, b->x, z1z1);
    mont_mul(F, s1, a->y, b->z);
    mont_mul(F, s1, s1, z2z2);
    mont_mul(F, s2, b->y, a->z);
    mont_mul(F, s2, s2, z1z1);
    if (bn_cmp(u1, u2, n) == 0) {
        if (bn_cmp(s1, s2, n) == 0) {
            pt_double(F, r, a);
        } else {
            bn_zero(r->z, n);
        }
        return;
    }
    mod_sub(F, h, u2, u1);
    mod_sub(F, rr, s2, s1);
    mont_mul(F, h2, h, h);
    mont_mul(F, h3, h, h2);
    mont_mul(F, u1h2, u1, h2);
    mont_mul(F, x3, rr, rr);
    mod_sub(F, x3, x3, h3);
    mod_sub(F, x3, x3, u1h2);
    mod_sub(F, x3, x3, u1h2);
    mod_sub(F, t, u1h2, x3);
    mont_mul(F, y3, rr, t);
    mont_mul(F, t, s1, h3);
    mod_sub(F, y3, y3, t);
    mont_mul(F, z3, a->z, b->z);
    mont_mul(F, z3, z3, h);
    fcopy(r->x, x3, n);
    fcopy(r->y, y3, n);
    fcopy(r->z, z3, n);
}

/* p - 2, para invertir con el pequeño teorema de Fermat. */
static void minus_two(uint8_t *out, const uint8_t *p, int len) {
    memcpy(out, p, len);
    for (int i = len - 1; i >= 0; i--) {
        if (out[i] >= 2) { out[i] -= 2; break; }
        out[i] = (uint8_t)(out[i] + 256 - 2);   /* Pide prestado (no pasa con p y n de estas curvas). */
        if (i > 0) out[i - 1]--;
        break;
    }
}

struct ec_work {
    struct mont F, N;
};

static bool ecdsa_check(struct ec_work *wk, const struct curve *C, const uint8_t *point, const uint8_t *digest,
                        size_t digest_len, const uint8_t *rb, size_t r_len, const uint8_t *sb, size_t s_len);

bool ecdsa_verify(enum ec_curve c, const uint8_t *point, size_t point_len, const uint8_t *digest,
                  size_t digest_len, const uint8_t *rb, size_t r_len, const uint8_t *sb, size_t s_len) {
    const struct curve *C = c == EC_P256 ? &p256 : &p384;
    if (point_len != (size_t)(1 + 2 * C->bytes) || point[0] != 0x04) return false;
    struct ec_work *wk = kzalloc(sizeof(*wk));
    if (wk == NULL) return false;
    bool ok = ecdsa_check(wk, C, point, digest, digest_len, rb, r_len, sb, s_len);
    kfree(wk);
    return ok;
}

static bool ecdsa_check(struct ec_work *wk, const struct curve *C, const uint8_t *point, const uint8_t *digest,
                        size_t digest_len, const uint8_t *rb, size_t r_len, const uint8_t *sb, size_t s_len) {
    int bytes = C->bytes;
    struct mont *Fp = &wk->F, *Np = &wk->N;
#define F (*Fp)
#define N (*Np)
    if (!mont_setup(&F, C->p, bytes) || !mont_setup(&N, C->n, bytes)) return false;
    int n = F.n;
    uint32_t qx[EC_LIMBS], qy[EC_LIMBS], r[EC_LIMBS], s[EC_LIMBS], e[EC_LIMBS];
    if (!bn_read(qx, n, point + 1, bytes) || !bn_read(qy, n, point + 1 + bytes, bytes)) return false;
    if (bn_cmp(qx, F.m, n) >= 0 || bn_cmp(qy, F.m, n) >= 0) return false;
    if (!bn_read(r, n, rb, r_len) || !bn_read(s, n, sb, s_len)) return false;
    if (bn_is_zero(r, n) || bn_is_zero(s, n) || bn_cmp(r, N.m, n) >= 0 || bn_cmp(s, N.m, n) >= 0) return false;
    /* e: los bits de la izquierda del resumen, tantos como tiene n. */
    size_t dl = digest_len < (size_t)bytes ? digest_len : (size_t)bytes;
    bn_read(e, n, digest, dl);
    if (bn_cmp(e, N.m, n) >= 0) bn_sub(e, e, N.m, n);

    /* La clave debe estar en la curva: y^2 = x^3 - 3x + b. */
    struct pt G, Q;
    uint32_t t1[EC_LIMBS], t2[EC_LIMBS], bm[EC_LIMBS], tmp[EC_LIMBS];
    to_mont(&F, Q.x, qx);
    to_mont(&F, Q.y, qy);
    fcopy(Q.z, F.one, n);
    bn_read(tmp, n, C->b, bytes);
    to_mont(&F, bm, tmp);
    mont_mul(&F, t1, Q.y, Q.y);
    mont_mul(&F, t2, Q.x, Q.x);
    mont_mul(&F, t2, t2, Q.x);
    mod_sub(&F, t2, t2, Q.x);
    mod_sub(&F, t2, t2, Q.x);
    mod_sub(&F, t2, t2, Q.x);
    mod_add(&F, t2, t2, bm);
    if (bn_cmp(t1, t2, n) != 0) return false;

    bn_read(tmp, n, C->gx, bytes);
    to_mont(&F, G.x, tmp);
    bn_read(tmp, n, C->gy, bytes);
    to_mont(&F, G.y, tmp);
    fcopy(G.z, F.one, n);

    /* w = s^-1 mod n; u1 = e w; u2 = r w. */
    uint8_t exp[48];
    uint32_t sm[EC_LIMBS], w[EC_LIMBS], u1[EC_LIMBS], u2[EC_LIMBS];
    minus_two(exp, C->n, bytes);
    to_mont(&N, sm, s);
    mont_pow(&N, w, sm, exp, bytes);         /* w en forma Montgomery */
    mont_mul(&N, u1, e, w);                  /* e normal * w Montgomery = e w normal */
    mont_mul(&N, u2, r, w);

    /* R = u1 G + u2 Q (truco de Shamir). */
    struct pt GQ, R;
    pt_add(&F, &GQ, &G, &Q);
    bn_zero(R.z, n);
    bn_zero(R.x, n);
    bn_zero(R.y, n);
    for (int i = n * 32 - 1; i >= 0; i--) {
        pt_double(&F, &R, &R);
        int b1 = (u1[i / 32] >> (i % 32)) & 1;
        int b2 = (u2[i / 32] >> (i % 32)) & 1;
        if (b1 && b2) pt_add(&F, &R, &R, &GQ);
        else if (b1) pt_add(&F, &R, &R, &G);
        else if (b2) pt_add(&F, &R, &R, &Q);
    }
    if (bn_is_zero(R.z, n)) return false;
    /* x = X / Z^2, y luego mod n. */
    uint32_t zi[EC_LIMBS], x[EC_LIMBS];
    minus_two(exp, C->p, bytes);
    mont_pow(&F, zi, R.z, exp, bytes);
    mont_mul(&F, zi, zi, zi);
    mont_mul(&F, x, R.x, zi);
    from_mont(&F, x, x);
    if (bn_cmp(x, N.m, n) >= 0) bn_sub(x, x, N.m, n);
    return bn_cmp(x, r, n) == 0;
#undef F
#undef N
}
