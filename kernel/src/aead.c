/* SPDX-License-Identifier: GPL-2.0-or-later */
/* ChaCha20-Poly1305 (RFC 8439) y AES-128-GCM (NIST SP 800-38D) para TLS.
 *
 * Todo se hace sin tablas que dependan de la clave ni ramas que dependan de
 * secretos, para que nadie pueda adivinar la clave midiendo tiempos: la
 * caja S de AES se calcula (inverso en GF(2^8)) en vez de leerse de una
 * tabla. Eso hace a AES lento; por eso MONE pide primero ChaCha20, que es
 * rápido y seguro sin ayuda del procesador. */
#include "aead.h"
#include "crypto.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

static uint32_t ld32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void st32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void st64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}

/* ---- ChaCha20 ---- */

#define ROTL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))
#define QR(a, b, c, d) \
    a += b; d ^= a; d = ROTL(d, 16); c += d; b ^= c; b = ROTL(b, 12); \
    a += b; d ^= a; d = ROTL(d, 8);  c += d; b ^= c; b = ROTL(b, 7)

static void chacha_block(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12], uint8_t out[64]) {
    uint32_t s[16], x[16];
    s[0] = 0x61707865; s[1] = 0x3320646e; s[2] = 0x79622d32; s[3] = 0x6b206574;
    for (int i = 0; i < 8; i++) s[4 + i] = ld32(key + 4 * i);
    s[12] = counter;
    for (int i = 0; i < 3; i++) s[13 + i] = ld32(nonce + 4 * i);
    for (int i = 0; i < 16; i++) x[i] = s[i];
    for (int i = 0; i < 10; i++) {
        QR(x[0], x[4], x[8], x[12]); QR(x[1], x[5], x[9], x[13]);
        QR(x[2], x[6], x[10], x[14]); QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]); QR(x[1], x[6], x[11], x[12]);
        QR(x[2], x[7], x[8], x[13]); QR(x[3], x[4], x[9], x[14]);
    }
    for (int i = 0; i < 16; i++) st32(out + 4 * i, x[i] + s[i]);
    crypto_wipe(x, sizeof(x));
    crypto_wipe(s, sizeof(s));
}

void chacha20_xor(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12],
                  const uint8_t *in, uint8_t *out, size_t len) {
    uint8_t ks[64];
    while (len > 0) {
        chacha_block(key, counter++, nonce, ks);
        size_t n = len < 64 ? len : 64;
        for (size_t i = 0; i < n; i++) out[i] = in[i] ^ ks[i];
        in += n;
        out += n;
        len -= n;
    }
    crypto_wipe(ks, sizeof(ks));
}

/* ---- Poly1305 (26 bits por parte, como poly1305-donna) ---- */

struct poly {
    uint32_t r[5], h[5], pad[4];
    uint8_t buf[16];
    size_t used;
};

static void poly_init(struct poly *p, const uint8_t key[32]) {
    p->r[0] = ld32(key + 0) & 0x3ffffff;
    p->r[1] = (ld32(key + 3) >> 2) & 0x3ffff03;
    p->r[2] = (ld32(key + 6) >> 4) & 0x3ffc0ff;
    p->r[3] = (ld32(key + 9) >> 6) & 0x3f03fff;
    p->r[4] = (ld32(key + 12) >> 8) & 0x00fffff;
    for (int i = 0; i < 5; i++) p->h[i] = 0;
    for (int i = 0; i < 4; i++) p->pad[i] = ld32(key + 16 + 4 * i);
    p->used = 0;
}

static void poly_blocks(struct poly *p, const uint8_t *m, size_t len, uint32_t hibit) {
    uint32_t r0 = p->r[0], r1 = p->r[1], r2 = p->r[2], r3 = p->r[3], r4 = p->r[4];
    uint32_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
    uint32_t h0 = p->h[0], h1 = p->h[1], h2 = p->h[2], h3 = p->h[3], h4 = p->h[4];
    while (len >= 16) {
        h0 += ld32(m + 0) & 0x3ffffff;
        h1 += (ld32(m + 3) >> 2) & 0x3ffffff;
        h2 += (ld32(m + 6) >> 4) & 0x3ffffff;
        h3 += (ld32(m + 9) >> 6) & 0x3ffffff;
        h4 += (ld32(m + 12) >> 8) | hibit;
        uint64_t d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
        uint64_t d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
        uint64_t d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
        uint64_t d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
        uint64_t d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;
        uint32_t c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x3ffffff;
        d1 += c; c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x3ffffff;
        d2 += c; c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x3ffffff;
        d3 += c; c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x3ffffff;
        d4 += c; c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x3ffffff;
        h0 += c * 5; c = h0 >> 26; h0 &= 0x3ffffff;
        h1 += c;
        m += 16;
        len -= 16;
    }
    p->h[0] = h0; p->h[1] = h1; p->h[2] = h2; p->h[3] = h3; p->h[4] = h4;
}

static void poly_update(struct poly *p, const uint8_t *m, size_t len) {
    if (p->used > 0) {
        size_t take = 16 - p->used < len ? 16 - p->used : len;
        memcpy(p->buf + p->used, m, take);
        p->used += take;
        m += take;
        len -= take;
        if (p->used < 16) return;
        poly_blocks(p, p->buf, 16, 1u << 24);
        p->used = 0;
    }
    size_t full = len & ~(size_t)15;
    poly_blocks(p, m, full, 1u << 24);
    m += full;
    len -= full;
    if (len > 0) {
        memcpy(p->buf, m, len);
        p->used = len;
    }
}

/* Rellena con ceros hasta 16 (como pide el AEAD de RFC 8439). */
static void poly_pad16(struct poly *p) {
    if (p->used > 0) {
        memset(p->buf + p->used, 0, 16 - p->used);
        poly_blocks(p, p->buf, 16, 1u << 24);
        p->used = 0;
    }
}

static void poly_final(struct poly *p, uint8_t mac[16]) {
    if (p->used > 0) {
        p->buf[p->used] = 1;
        memset(p->buf + p->used + 1, 0, 16 - p->used - 1);
        poly_blocks(p, p->buf, 16, 0);
    }
    uint32_t h0 = p->h[0], h1 = p->h[1], h2 = p->h[2], h3 = p->h[3], h4 = p->h[4];
    uint32_t c = h1 >> 26; h1 &= 0x3ffffff;
    h2 += c; c = h2 >> 26; h2 &= 0x3ffffff;
    h3 += c; c = h3 >> 26; h3 &= 0x3ffffff;
    h4 += c; c = h4 >> 26; h4 &= 0x3ffffff;
    h0 += c * 5; c = h0 >> 26; h0 &= 0x3ffffff;
    h1 += c;
    uint32_t g0 = h0 + 5; c = g0 >> 26; g0 &= 0x3ffffff;
    uint32_t g1 = h1 + c; c = g1 >> 26; g1 &= 0x3ffffff;
    uint32_t g2 = h2 + c; c = g2 >> 26; g2 &= 0x3ffffff;
    uint32_t g3 = h3 + c; c = g3 >> 26; g3 &= 0x3ffffff;
    uint32_t g4 = h4 + c - (1u << 26);
    uint32_t mask = (g4 >> 31) - 1;   /* Todo unos si h >= p (usar g). */
    g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
    mask = ~mask;
    h0 = (h0 & mask) | g0; h1 = (h1 & mask) | g1; h2 = (h2 & mask) | g2;
    h3 = (h3 & mask) | g3; h4 = (h4 & mask) | g4;
    h0 = h0 | (h1 << 26);
    h1 = (h1 >> 6) | (h2 << 20);
    h2 = (h2 >> 12) | (h3 << 14);
    h3 = (h3 >> 18) | (h4 << 8);
    uint64_t f = (uint64_t)h0 + p->pad[0]; h0 = (uint32_t)f;
    f = (uint64_t)h1 + p->pad[1] + (f >> 32); h1 = (uint32_t)f;
    f = (uint64_t)h2 + p->pad[2] + (f >> 32); h2 = (uint32_t)f;
    f = (uint64_t)h3 + p->pad[3] + (f >> 32); h3 = (uint32_t)f;
    st32(mac, h0); st32(mac + 4, h1); st32(mac + 8, h2); st32(mac + 12, h3);
    crypto_wipe(p, sizeof(*p));
}

static void chachapoly_tag(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aad_len,
                           const uint8_t *ct, size_t len, uint8_t tag[16]) {
    uint8_t block0[64];
    chacha_block(key, 0, nonce, block0);
    struct poly p;
    poly_init(&p, block0);
    crypto_wipe(block0, sizeof(block0));
    poly_update(&p, aad, aad_len);
    poly_pad16(&p);
    poly_update(&p, ct, len);
    poly_pad16(&p);
    uint8_t lens[16];
    st64(lens, aad_len);
    st64(lens + 8, len);
    poly_update(&p, lens, 16);
    poly_final(&p, tag);
}

/* ---- AES-128 ---- */

/* Producto en GF(2^8) sin ramas (x^8 + x^4 + x^3 + x + 1). */
static uint8_t gmul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    for (int i = 0; i < 8; i++) {
        r ^= (uint8_t)(-(b & 1)) & a;
        uint8_t hi = (uint8_t)(-(a >> 7));
        a = (uint8_t)((a << 1) ^ (hi & 0x1b));
        b >>= 1;
    }
    return r;
}

/* Caja S de AES calculada: inverso (x^254) y transformación afín. */
static uint8_t sbox(uint8_t x) {
    uint8_t x2 = gmul(x, x);
    uint8_t x3 = gmul(x2, x);
    uint8_t x6 = gmul(x3, x3);
    uint8_t x12 = gmul(x6, x6);
    uint8_t x15 = gmul(x12, x3);
    uint8_t x30 = gmul(x15, x15);
    uint8_t x60 = gmul(x30, x30);
    uint8_t x120 = gmul(x60, x60);
    uint8_t x240 = gmul(x120, x120);
    uint8_t x252 = gmul(x240, x12);
    uint8_t b = gmul(x252, x2);
    uint8_t s = b;
    for (int i = 1; i <= 4; i++) s ^= (uint8_t)((b << i) | (b >> (8 - i)));
    return s ^ 0x63;
}

void aes128_expand(uint32_t rk[44], const uint8_t key[16]) {
    for (int i = 0; i < 4; i++) {
        rk[i] = (uint32_t)key[4 * i] << 24 | (uint32_t)key[4 * i + 1] << 16 | (uint32_t)key[4 * i + 2] << 8 | key[4 * i + 3];
    }
    uint8_t rcon = 1;
    for (int i = 4; i < 44; i++) {
        uint32_t t = rk[i - 1];
        if (i % 4 == 0) {
            t = (t << 8) | (t >> 24);
            t = (uint32_t)sbox((uint8_t)(t >> 24)) << 24 | (uint32_t)sbox((uint8_t)(t >> 16)) << 16
              | (uint32_t)sbox((uint8_t)(t >> 8)) << 8 | sbox((uint8_t)t);
            t ^= (uint32_t)rcon << 24;
            rcon = gmul(rcon, 2);
        }
        rk[i] = rk[i - 4] ^ t;
    }
}

void aes128_encrypt(const uint32_t rk[44], const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16];
    for (int i = 0; i < 16; i++) s[i] = in[i] ^ (uint8_t)(rk[i / 4] >> (24 - 8 * (i % 4)));
    for (int round = 1; round <= 10; round++) {
        uint8_t t[16];
        /* SubBytes + ShiftRows. */
        for (int c = 0; c < 4; c++) {
            for (int r = 0; r < 4; r++) t[4 * c + r] = sbox(s[4 * ((c + r) % 4) + r]);
        }
        /* MixColumns (menos en la última vuelta). */
        if (round != 10) {
            for (int c = 0; c < 4; c++) {
                uint8_t a0 = t[4 * c], a1 = t[4 * c + 1], a2 = t[4 * c + 2], a3 = t[4 * c + 3];
                t[4 * c] = gmul(a0, 2) ^ gmul(a1, 3) ^ a2 ^ a3;
                t[4 * c + 1] = a0 ^ gmul(a1, 2) ^ gmul(a2, 3) ^ a3;
                t[4 * c + 2] = a0 ^ a1 ^ gmul(a2, 2) ^ gmul(a3, 3);
                t[4 * c + 3] = gmul(a0, 3) ^ a1 ^ a2 ^ gmul(a3, 2);
            }
        }
        for (int i = 0; i < 16; i++) s[i] = t[i] ^ (uint8_t)(rk[round * 4 + i / 4] >> (24 - 8 * (i % 4)));
    }
    memcpy(out, s, 16);
}

/* ---- GHASH ---- */

static uint64_t be64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v = (v << 8) | p[i];
    return v;
}

static void put_be64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (56 - 8 * i));
}

/* y = y * h en GF(2^128), bit por bit y sin ramas. */
static void gf128_mul(uint64_t y[2], const uint64_t h[2]) {
    uint64_t zh = 0, zl = 0, vh = h[0], vl = h[1];
    for (int i = 0; i < 128; i++) {
        uint64_t bit = i < 64 ? (y[0] >> (63 - i)) & 1 : (y[1] >> (127 - i)) & 1;
        uint64_t m = -bit;
        zh ^= vh & m;
        zl ^= vl & m;
        uint64_t lsb = -(vl & 1);
        vl = (vl >> 1) | (vh << 63);
        vh = (vh >> 1) ^ (0xe100000000000000ull & lsb);
    }
    y[0] = zh;
    y[1] = zl;
}

static void ghash_update(uint64_t y[2], const uint64_t h[2], const uint8_t *p, size_t len) {
    while (len > 0) {
        uint8_t b[16] = { 0 };
        size_t n = len < 16 ? len : 16;
        memcpy(b, p, n);
        y[0] ^= be64(b);
        y[1] ^= be64(b + 8);
        gf128_mul(y, h);
        p += n;
        len -= n;
    }
}

static void gcm_ctr(const struct aead *a, const uint8_t nonce[12], const uint8_t *in, uint8_t *out, size_t len) {
    uint8_t ctr[16], ks[16];
    memcpy(ctr, nonce, 12);
    uint32_t n = 2;   /* El 1 es para la etiqueta. */
    while (len > 0) {
        ctr[12] = (uint8_t)(n >> 24); ctr[13] = (uint8_t)(n >> 16); ctr[14] = (uint8_t)(n >> 8); ctr[15] = (uint8_t)n;
        aes128_encrypt(a->aes_rk, ctr, ks);
        size_t k = len < 16 ? len : 16;
        for (size_t i = 0; i < k; i++) out[i] = in[i] ^ ks[i];
        in += k;
        out += k;
        len -= k;
        n++;
    }
    crypto_wipe(ks, sizeof(ks));
}

static void gcm_tag(const struct aead *a, const uint8_t nonce[12], const uint8_t *aad, size_t aad_len,
                    const uint8_t *ct, size_t len, uint8_t tag[16]) {
    uint64_t y[2] = { 0, 0 };
    ghash_update(y, a->gcm_h, aad, aad_len);
    ghash_update(y, a->gcm_h, ct, len);
    y[0] ^= (uint64_t)aad_len * 8;
    y[1] ^= (uint64_t)len * 8;
    gf128_mul(y, a->gcm_h);
    uint8_t j0[16], ek[16];
    memcpy(j0, nonce, 12);
    j0[12] = 0; j0[13] = 0; j0[14] = 0; j0[15] = 1;
    aes128_encrypt(a->aes_rk, j0, ek);
    put_be64(tag, y[0]);
    put_be64(tag + 8, y[1]);
    for (int i = 0; i < 16; i++) tag[i] ^= ek[i];
    crypto_wipe(ek, sizeof(ek));
}

/* ---- AEAD ---- */

void aead_init(struct aead *a, enum aead_kind kind, const uint8_t *key) {
    memset(a, 0, sizeof(*a));
    a->kind = kind;
    if (kind == AEAD_CHACHA20_POLY1305) {
        memcpy(a->key, key, 32);
    } else {
        memcpy(a->key, key, 16);
        aes128_expand(a->aes_rk, key);
        uint8_t zero[16] = { 0 }, h[16];
        aes128_encrypt(a->aes_rk, zero, h);
        a->gcm_h[0] = be64(h);
        a->gcm_h[1] = be64(h + 8);
    }
}

void aead_wipe(struct aead *a) {
    crypto_wipe(a, sizeof(*a));
}

void aead_seal(const struct aead *a, const uint8_t nonce[AEAD_NONCE], const uint8_t *aad, size_t aad_len,
               const uint8_t *in, size_t len, uint8_t *out, uint8_t tag[AEAD_TAG]) {
    if (a->kind == AEAD_CHACHA20_POLY1305) {
        chacha20_xor(a->key, 1, nonce, in, out, len);
        chachapoly_tag(a->key, nonce, aad, aad_len, out, len, tag);
    } else {
        gcm_ctr(a, nonce, in, out, len);
        gcm_tag(a, nonce, aad, aad_len, out, len, tag);
    }
}

bool aead_open(const struct aead *a, const uint8_t nonce[AEAD_NONCE], const uint8_t *aad, size_t aad_len,
               const uint8_t *in, size_t len, const uint8_t tag[AEAD_TAG], uint8_t *out) {
    uint8_t want[16];
    if (a->kind == AEAD_CHACHA20_POLY1305) {
        chachapoly_tag(a->key, nonce, aad, aad_len, in, len, want);
    } else {
        gcm_tag(a, nonce, aad, aad_len, in, len, want);
    }
    bool ok = crypto_equal(want, tag, 16);
    if (!ok) return false;
    if (a->kind == AEAD_CHACHA20_POLY1305) {
        chacha20_xor(a->key, 1, nonce, in, out, len);
    } else {
        gcm_ctr(a, nonce, in, out, len);
    }
    return true;
}
