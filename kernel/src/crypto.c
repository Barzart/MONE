/* SPDX-License-Identifier: GPL-2.0-or-later */
/* SHA-256 (FIPS 180-4), HMAC (RFC 2104) y PBKDF2 (RFC 8018).
 *
 * Las contraseñas de los usuarios nunca se guardan: se guarda PBKDF2 de la
 * contraseña con una sal al azar y muchas vueltas, así quien copie el
 * archivo de usuarios tiene que probar contraseña por contraseña, y cada
 * prueba es lenta. */
#include "crypto.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void block(uint32_t h[8], const uint8_t p[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = hh + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
        uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

void sha256_init(struct sha256 *s) {
    static const uint32_t iv[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    };
    memcpy(s->h, iv, sizeof(iv));
    s->len = 0;
    s->used = 0;
}

void sha256_update(struct sha256 *s, const void *data, size_t n) {
    const uint8_t *p = data;
    s->len += n;
    while (n > 0) {
        size_t take = 64 - s->used < n ? 64 - s->used : n;
        memcpy(s->buf + s->used, p, take);
        s->used += take;
        p += take;
        n -= take;
        if (s->used == 64) {
            block(s->h, s->buf);
            s->used = 0;
        }
    }
}

void sha256_final(struct sha256 *s, uint8_t out[SHA256_SIZE]) {
    uint64_t bits = s->len * 8;
    uint8_t pad = 0x80;
    sha256_update(s, &pad, 1);
    pad = 0;
    while (s->used != 56) sha256_update(s, &pad, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha256_update(s, len, 8);
    for (int i = 0; i < 8; i++) {
        out[i * 4] = (uint8_t)(s->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(s->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(s->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)s->h[i];
    }
    crypto_wipe(s, sizeof(*s));
}

void sha256(const void *data, size_t n, uint8_t out[SHA256_SIZE]) {
    struct sha256 s;
    sha256_init(&s);
    sha256_update(&s, data, n);
    sha256_final(&s, out);
}

/* HMAC con las dos mitades ya preparadas: PBKDF2 las reutiliza en cada vuelta. */
struct hmac {
    struct sha256 inner, outer;
};

static void hmac_setup(struct hmac *m, const void *key, size_t key_len) {
    uint8_t k[64], pad[64];
    memset(k, 0, sizeof(k));
    if (key_len > 64) sha256(key, key_len, k);
    else memcpy(k, key, key_len);
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    sha256_init(&m->inner);
    sha256_update(&m->inner, pad, 64);
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    sha256_init(&m->outer);
    sha256_update(&m->outer, pad, 64);
    crypto_wipe(k, sizeof(k));
    crypto_wipe(pad, sizeof(pad));
}

static void hmac_run(const struct hmac *m, const void *msg, size_t n, uint8_t out[SHA256_SIZE]) {
    struct sha256 s = m->inner;
    uint8_t inner[SHA256_SIZE];
    sha256_update(&s, msg, n);
    sha256_final(&s, inner);
    s = m->outer;
    sha256_update(&s, inner, sizeof(inner));
    sha256_final(&s, out);
    crypto_wipe(inner, sizeof(inner));
}

void hmac_sha256(const void *key, size_t key_len, const void *msg, size_t msg_len, uint8_t out[SHA256_SIZE]) {
    struct hmac m;
    hmac_setup(&m, key, key_len);
    hmac_run(&m, msg, msg_len, out);
    crypto_wipe(&m, sizeof(m));
}

void pbkdf2_sha256(const void *password, size_t password_len, const void *salt, size_t salt_len,
                   uint32_t iterations, uint8_t *out, size_t out_len) {
    struct hmac m;
    hmac_setup(&m, password, password_len);
    uint8_t u[SHA256_SIZE], t[SHA256_SIZE], first[128];
    for (uint32_t blk = 1; out_len > 0; blk++) {
        /* U1 = HMAC(P, S || INT(blk)); la sal se limita a 124 bytes. */
        size_t sl = salt_len > sizeof(first) - 4 ? sizeof(first) - 4 : salt_len;
        memcpy(first, salt, sl);
        first[sl] = (uint8_t)(blk >> 24);
        first[sl + 1] = (uint8_t)(blk >> 16);
        first[sl + 2] = (uint8_t)(blk >> 8);
        first[sl + 3] = (uint8_t)blk;
        hmac_run(&m, first, sl + 4, u);
        memcpy(t, u, sizeof(t));
        for (uint32_t i = 1; i < iterations; i++) {
            hmac_run(&m, u, sizeof(u), u);
            for (int j = 0; j < SHA256_SIZE; j++) t[j] ^= u[j];
        }
        size_t take = out_len < SHA256_SIZE ? out_len : SHA256_SIZE;
        memcpy(out, t, take);
        out += take;
        out_len -= take;
    }
    crypto_wipe(&m, sizeof(m));
    crypto_wipe(u, sizeof(u));
    crypto_wipe(t, sizeof(t));
}

bool crypto_equal(const void *a, const void *b, size_t n) {
    const volatile uint8_t *x = a, *y = b;
    uint8_t diff = 0;
    for (size_t i = 0; i < n; i++) diff |= x[i] ^ y[i];
    return diff == 0;
}

void crypto_wipe(void *p, size_t n) {
    volatile uint8_t *v = p;
    while (n-- > 0) *v++ = 0;
}
