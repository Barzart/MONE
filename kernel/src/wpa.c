/* SPDX-License-Identifier: GPL-2.0-or-later */
/* El cifrado de WPA2-Personal (ver wpa.h). Se prueba en Linux contra
 * hashlib y la biblioteca cryptography de Python (make prueba-cripto). */
#include "wpa.h"
#include "aead.h"
#include "crypto.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

/* ---- SHA-1 ---- */

struct sha1 {
    uint32_t h[5];
    uint8_t buf[64];
    size_t len;
    uint64_t total;
};

static uint32_t rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

static void sha1_block(struct sha1 *s, const uint8_t *p) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5a827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ed9eba1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8f1bbcdc; }
        else { f = b ^ c ^ d; k = 0xca62c1d6; }
        uint32_t t = rol(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol(b, 30); b = a; a = t;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e;
}

static void sha1_init(struct sha1 *s) {
    static const uint32_t iv[5] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0 };
    memcpy(s->h, iv, sizeof(iv));
    s->len = 0;
    s->total = 0;
}

static void sha1_update(struct sha1 *s, const void *data, size_t n) {
    const uint8_t *p = data;
    s->total += n;
    while (n > 0) {
        size_t k = 64 - s->len < n ? 64 - s->len : n;
        memcpy(s->buf + s->len, p, k);
        s->len += k;
        p += k;
        n -= k;
        if (s->len == 64) {
            sha1_block(s, s->buf);
            s->len = 0;
        }
    }
}

static void sha1_final(struct sha1 *s, uint8_t out[SHA1_SIZE]) {
    uint64_t bits = s->total * 8;
    uint8_t pad = 0x80;
    sha1_update(s, &pad, 1);
    uint8_t zero = 0;
    while (s->len != 56) sha1_update(s, &zero, 1);
    uint8_t l[8];
    for (int i = 0; i < 8; i++) l[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha1_update(s, l, 8);
    for (int i = 0; i < 5; i++) {
        out[4 * i] = (uint8_t)(s->h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(s->h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(s->h[i] >> 8);
        out[4 * i + 3] = (uint8_t)s->h[i];
    }
    crypto_wipe(s, sizeof(*s));
}

void sha1(const void *data, size_t n, uint8_t out[SHA1_SIZE]) {
    struct sha1 s;
    sha1_init(&s);
    sha1_update(&s, data, n);
    sha1_final(&s, out);
}

/* HMAC con las dos mitades ya preparadas (PBKDF2 las reusa 4096 veces). */
struct hmac1 {
    struct sha1 in, out;
};

static void hmac1_init(struct hmac1 *h, const void *key, size_t key_len) {
    uint8_t k[64] = { 0 };
    if (key_len > 64) sha1(key, key_len, k);
    else memcpy(k, key, key_len);
    uint8_t pad[64];
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    sha1_init(&h->in);
    sha1_update(&h->in, pad, 64);
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    sha1_init(&h->out);
    sha1_update(&h->out, pad, 64);
    crypto_wipe(k, sizeof(k));
    crypto_wipe(pad, sizeof(pad));
}

/* Un HMAC completo de msg (en dos trozos) con las mitades preparadas. */
static void hmac1_run(const struct hmac1 *h, const void *a, size_t a_len, const void *b, size_t b_len,
                      uint8_t out[SHA1_SIZE]) {
    struct sha1 s = h->in;
    sha1_update(&s, a, a_len);
    if (b_len) sha1_update(&s, b, b_len);
    uint8_t inner[SHA1_SIZE];
    sha1_final(&s, inner);
    s = h->out;
    sha1_update(&s, inner, SHA1_SIZE);
    sha1_final(&s, out);
    crypto_wipe(inner, sizeof(inner));
}

void hmac_sha1(const void *key, size_t key_len, const void *msg, size_t msg_len, uint8_t out[SHA1_SIZE]) {
    struct hmac1 h;
    hmac1_init(&h, key, key_len);
    hmac1_run(&h, msg, msg_len, NULL, 0, out);
    crypto_wipe(&h, sizeof(h));
}

bool wpa_pmk(const char *pass, size_t pass_len, const uint8_t *ssid, size_t ssid_len, uint8_t pmk[32]) {
    if (pass_len < 8 || pass_len > 63 || ssid_len == 0 || ssid_len > 32) return false;
    for (size_t i = 0; i < pass_len; i++)
        if ((uint8_t)pass[i] < 32 || (uint8_t)pass[i] > 126) return false;   /* Solo ASCII imprimible. */
    struct hmac1 h;
    hmac1_init(&h, pass, pass_len);
    for (uint32_t block = 1; block <= 2; block++) {
        uint8_t cnt[4] = { 0, 0, 0, (uint8_t)block };
        uint8_t u[SHA1_SIZE], t[SHA1_SIZE];
        hmac1_run(&h, ssid, ssid_len, cnt, 4, u);
        memcpy(t, u, SHA1_SIZE);
        for (int i = 1; i < 4096; i++) {
            hmac1_run(&h, u, SHA1_SIZE, NULL, 0, u);
            for (int j = 0; j < SHA1_SIZE; j++) t[j] ^= u[j];
        }
        memcpy(pmk + (block - 1) * SHA1_SIZE, t, block == 1 ? SHA1_SIZE : 32 - SHA1_SIZE);
        crypto_wipe(u, sizeof(u));
        crypto_wipe(t, sizeof(t));
    }
    crypto_wipe(&h, sizeof(h));
    return true;
}

void wpa_prf(const uint8_t *key, size_t key_len, const char *label, const uint8_t *data, size_t data_len,
             uint8_t *out, size_t out_len) {
    struct hmac1 h;
    hmac1_init(&h, key, key_len);
    size_t label_len = 0;
    while (label[label_len]) label_len++;
    uint8_t msg[128 + 100];
    /* etiqueta || 0 || datos || i */
    if (label_len + data_len + 2 > sizeof(msg)) {
        memset(out, 0, out_len);
        crypto_wipe(&h, sizeof(h));
        return;
    }
    size_t n = 0;
    memcpy(msg, label, label_len);
    n = label_len;
    msg[n++] = 0;
    memcpy(msg + n, data, data_len);
    n += data_len;
    for (uint8_t i = 0; out_len > 0; i++) {
        msg[n] = i;
        uint8_t d[SHA1_SIZE];
        hmac1_run(&h, msg, n + 1, NULL, 0, d);
        size_t k = out_len < SHA1_SIZE ? out_len : SHA1_SIZE;
        memcpy(out, d, k);
        out += k;
        out_len -= k;
        crypto_wipe(d, sizeof(d));
    }
    crypto_wipe(&h, sizeof(h));
}

static int cmp(const uint8_t *a, const uint8_t *b, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}

void wpa_ptk(const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6], const uint8_t anonce[32],
             const uint8_t snonce[32], struct wpa_ptk *ptk) {
    uint8_t data[76];
    bool a_first = cmp(aa, spa, 6) < 0;
    memcpy(data, a_first ? aa : spa, 6);
    memcpy(data + 6, a_first ? spa : aa, 6);
    bool an_first = cmp(anonce, snonce, 32) < 0;
    memcpy(data + 12, an_first ? anonce : snonce, 32);
    memcpy(data + 44, an_first ? snonce : anonce, 32);
    uint8_t k[48];
    wpa_prf(pmk, 32, "Pairwise key expansion", data, sizeof(data), k, sizeof(k));
    memcpy(ptk->kck, k, 16);
    memcpy(ptk->kek, k + 16, 16);
    memcpy(ptk->tk, k + 32, 16);
    crypto_wipe(k, sizeof(k));
}

void wpa_eapol_mic(const uint8_t kck[16], const uint8_t *msg, size_t len, uint8_t mic[16]) {
    uint8_t d[SHA1_SIZE];
    hmac_sha1(kck, 16, msg, len, d);
    memcpy(mic, d, 16);
    crypto_wipe(d, sizeof(d));
}

/* ---- AES-128 al revés ---- */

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

/* Caja S inversa calculada: afín inversa y luego el inverso (x^254). */
static uint8_t inv_sbox(uint8_t s) {
    uint8_t x = (uint8_t)(((s << 1) | (s >> 7)) ^ ((s << 3) | (s >> 5)) ^ ((s << 6) | (s >> 2)) ^ 0x05);
    uint8_t x2 = gmul(x, x), x3 = gmul(x2, x), x6 = gmul(x3, x3), x12 = gmul(x6, x6);
    uint8_t x15 = gmul(x12, x3), x30 = gmul(x15, x15), x60 = gmul(x30, x30), x120 = gmul(x60, x60);
    uint8_t x240 = gmul(x120, x120), x252 = gmul(x240, x12);
    return gmul(x252, x2);
}

void aes128_decrypt(const uint32_t rk[44], const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16], t[16];
    for (int i = 0; i < 16; i++) s[i] = in[i] ^ (uint8_t)(rk[40 + i / 4] >> (24 - 8 * (i % 4)));
    for (int round = 9; round >= 0; round--) {
        /* InvShiftRows + InvSubBytes. */
        for (int c = 0; c < 4; c++)
            for (int r = 0; r < 4; r++) t[4 * ((c + r) % 4) + r] = inv_sbox(s[4 * c + r]);
        for (int i = 0; i < 16; i++) t[i] ^= (uint8_t)(rk[round * 4 + i / 4] >> (24 - 8 * (i % 4)));
        if (round == 0) break;
        for (int c = 0; c < 4; c++) {   /* InvMixColumns. */
            uint8_t a0 = t[4 * c], a1 = t[4 * c + 1], a2 = t[4 * c + 2], a3 = t[4 * c + 3];
            s[4 * c] = gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9);
            s[4 * c + 1] = gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13);
            s[4 * c + 2] = gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11);
            s[4 * c + 3] = gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14);
        }
    }
    memcpy(out, t, 16);
    crypto_wipe(s, sizeof(s));
    crypto_wipe(t, sizeof(t));
}

bool aes_unwrap(const uint8_t kek[16], const uint8_t *in, size_t len, uint8_t *out) {
    if (len < 24 || len % 8 != 0 || len > 512) return false;
    size_t n = len / 8 - 1;
    uint32_t rk[44];
    aes128_expand(rk, kek);
    uint8_t a[8], r[512], b[16];
    memcpy(a, in, 8);
    memcpy(r, in + 8, len - 8);
    for (int j = 5; j >= 0; j--) {
        for (size_t i = n; i >= 1; i--) {
            uint64_t t = (uint64_t)n * (uint64_t)j + i;
            memcpy(b, a, 8);
            for (int k = 0; k < 8; k++) b[7 - k] ^= (uint8_t)(t >> (8 * k));
            memcpy(b + 8, r + (i - 1) * 8, 8);
            aes128_decrypt(rk, b, b);
            memcpy(a, b, 8);
            memcpy(r + (i - 1) * 8, b + 8, 8);
        }
    }
    static const uint8_t iv[8] = { 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6 };
    bool ok = crypto_equal(a, iv, 8);
    if (ok) memcpy(out, r, len - 8);
    crypto_wipe(rk, sizeof(rk));
    crypto_wipe(r, sizeof(r));
    crypto_wipe(b, sizeof(b));
    return ok;
}

/* ---- AES-CCM (CCMP) ---- */

static void ccm_mac(const uint32_t rk[44], const uint8_t nonce[13], const uint8_t *aad, size_t aad_len,
                    const uint8_t *data, size_t len, uint8_t x[16]) {
    uint8_t b[16];
    b[0] = (aad_len ? 0x40 : 0) | (((CCMP_MIC - 2) / 2) << 3) | 1;
    memcpy(b + 1, nonce, 13);
    b[14] = (uint8_t)(len >> 8);
    b[15] = (uint8_t)len;
    aes128_encrypt(rk, b, x);
    if (aad_len) {
        /* Largo de la AAD (2 bytes) y la AAD, en bloques con ceros al final. */
        size_t pos = 0;
        uint8_t blk[16];
        memset(blk, 0, 16);
        blk[0] = (uint8_t)(aad_len >> 8);
        blk[1] = (uint8_t)aad_len;
        size_t fill = 2;
        while (pos < aad_len || fill > 0) {
            while (fill < 16 && pos < aad_len) blk[fill++] = aad[pos++];
            for (int i = 0; i < 16; i++) x[i] ^= blk[i];
            aes128_encrypt(rk, x, x);
            memset(blk, 0, 16);
            fill = 0;
        }
    }
    for (size_t off = 0; off < len; off += 16) {
        size_t k = len - off < 16 ? len - off : 16;
        for (size_t i = 0; i < k; i++) x[i] ^= data[off + i];
        aes128_encrypt(rk, x, x);
    }
}

static void ccm_ctr(const uint32_t rk[44], const uint8_t nonce[13], uint16_t counter, uint8_t ks[16]) {
    uint8_t a[16];
    a[0] = 1;   /* L - 1 */
    memcpy(a + 1, nonce, 13);
    a[14] = (uint8_t)(counter >> 8);
    a[15] = (uint8_t)counter;
    aes128_encrypt(rk, a, ks);
}

static void ccm_crypt(const uint32_t rk[44], const uint8_t nonce[13], const uint8_t *in, size_t len, uint8_t *out) {
    uint8_t ks[16];
    for (size_t off = 0; off < len; off += 16) {
        ccm_ctr(rk, nonce, (uint16_t)(off / 16 + 1), ks);
        size_t k = len - off < 16 ? len - off : 16;
        for (size_t i = 0; i < k; i++) out[off + i] = in[off + i] ^ ks[i];
    }
    crypto_wipe(ks, sizeof(ks));
}

void ccm_seal(const uint32_t rk[44], const uint8_t nonce[13], const uint8_t *aad, size_t aad_len,
              const uint8_t *in, size_t len, uint8_t *out, uint8_t mic[CCMP_MIC]) {
    uint8_t x[16], s0[16];
    ccm_mac(rk, nonce, aad, aad_len, in, len, x);
    ccm_ctr(rk, nonce, 0, s0);
    for (int i = 0; i < CCMP_MIC; i++) mic[i] = x[i] ^ s0[i];
    ccm_crypt(rk, nonce, in, len, out);
    crypto_wipe(x, sizeof(x));
    crypto_wipe(s0, sizeof(s0));
}

bool ccm_open(const uint32_t rk[44], const uint8_t nonce[13], const uint8_t *aad, size_t aad_len,
              const uint8_t *in, size_t len, const uint8_t mic[CCMP_MIC], uint8_t *out) {
    /* Descifrar primero (a out) para calcular el MIC sobre el texto claro;
     * si no cuadra, se borra lo descifrado. */
    ccm_crypt(rk, nonce, in, len, out);
    uint8_t x[16], s0[16], want[CCMP_MIC];
    ccm_mac(rk, nonce, aad, aad_len, out, len, x);
    ccm_ctr(rk, nonce, 0, s0);
    for (int i = 0; i < CCMP_MIC; i++) want[i] = x[i] ^ s0[i];
    bool ok = crypto_equal(want, mic, CCMP_MIC);
    if (!ok) memset(out, 0, len);
    crypto_wipe(x, sizeof(x));
    crypto_wipe(s0, sizeof(s0));
    return ok;
}
