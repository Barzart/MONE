/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Generador aleatorio del kernel: ChaCha20 con "borrado rápido de la
 * clave" (tras cada pedido la clave se reemplaza con salida nueva, así que
 * quien lea la memoria después no puede reconstruir números ya entregados).
 * La entropía que llega de las interrupciones se junta en un depósito y se
 * mezcla con la clave en el siguiente pedido. */
#include <stdbool.h>
#include "random.h"
#include "rtc.h"
void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

static uint32_t key[8];
static uint64_t counter;
static uint64_t pool[4];
static unsigned pool_pos;

static inline uint64_t rdtsc(void) {
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static inline uint64_t irq_save(void) {
    uint64_t flags;
    __asm__ volatile ("pushfq; pop %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static inline void irq_restore(uint64_t flags) {
    if (flags & 0x200) __asm__ volatile ("sti" : : : "memory");
}

static void cpuid(uint32_t leaf, uint32_t sub, uint32_t r[4]) {
    __asm__ volatile ("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(sub));
}

/* RDSEED (mejor) o RDRAND; false si el procesador no tiene ninguna. */
static bool hw_random(uint64_t *out) {
    static int have = -1; /* bit 0: RDRAND, bit 1: RDSEED */
    if (have < 0) {
        uint32_t r[4];
        have = 0;
        cpuid(0, 0, r);
        uint32_t max = r[0];
        cpuid(1, 0, r);
        if (r[2] & (1u << 30)) have |= 1;
        if (max >= 7) {
            cpuid(7, 0, r);
            if (r[1] & (1u << 18)) have |= 2;
        }
    }
    for (int tries = 0; tries < 10; tries++) {
        uint64_t v;
        uint8_t ok = 0;
        if (have & 2) {
            __asm__ volatile ("rdseed %0; setc %1" : "=r"(v), "=qm"(ok));
        } else if (have & 1) {
            __asm__ volatile ("rdrand %0; setc %1" : "=r"(v), "=qm"(ok));
        } else {
            return false;
        }
        if (ok) { *out = v; return true; }
    }
    return false;
}

#define ROTL(v, n) (((v) << (n)) | ((v) >> (32 - (n))))
#define ROTL64(v, n) (((v) << (n)) | ((v) >> (64 - (n))))
#define QR(a, b, c, d) \
    a += b; d ^= a; d = ROTL(d, 16); c += d; b ^= c; b = ROTL(b, 12); \
    a += b; d ^= a; d = ROTL(d, 8);  c += d; b ^= c; b = ROTL(b, 7)

static void chacha_block(uint32_t out[16], uint64_t ctr, uint64_t nonce) {
    uint32_t s[16] = {
        0x61707865, 0x3320646e, 0x79622d32, 0x6b206574,
        key[0], key[1], key[2], key[3], key[4], key[5], key[6], key[7],
        (uint32_t)ctr, (uint32_t)(ctr >> 32), (uint32_t)nonce, (uint32_t)(nonce >> 32),
    };
    uint32_t x[16];
    memcpy(x, s, sizeof(x));
    for (int i = 0; i < 10; i++) {
        QR(x[0], x[4], x[8],  x[12]); QR(x[1], x[5], x[9],  x[13]);
        QR(x[2], x[6], x[10], x[14]); QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]); QR(x[1], x[6], x[11], x[12]);
        QR(x[2], x[7], x[8],  x[13]); QR(x[3], x[4], x[9],  x[14]);
    }
    for (int i = 0; i < 16; i++) out[i] = x[i] + s[i];
    memset(x, 0, sizeof(x));
    memset(s, 0, sizeof(s));
}

void random_add_entropy(uint64_t value) {
    /* Sin candado: se llama con las interrupciones desactivadas. */
    unsigned i = pool_pos++ & 3;
    pool[i] = ROTL64(pool[i], 13) ^ value ^ rdtsc();
}

/* Junta el depósito y la entropía del hardware con la clave. Interrupciones
 * desactivadas. */
static void reseed(void) {
    uint64_t hw;
    for (int i = 0; i < 4; i++) {
        uint64_t extra = pool[i] ^ rdtsc();
        if (hw_random(&hw)) extra ^= hw;
        key[i * 2] ^= (uint32_t)extra;
        key[i * 2 + 1] ^= (uint32_t)(extra >> 32);
        pool[i] = 0;
    }
}

void random_bytes(void *out, size_t len) {
    uint8_t *p = out;
    uint32_t block[16];
    uint64_t flags = irq_save();
    reseed();
    uint64_t nonce = rdtsc();
    while (len > 0) {
        chacha_block(block, counter++, nonce);
        size_t n = len < sizeof(block) ? len : sizeof(block);
        memcpy(p, block, n);
        p += n;
        len -= n;
    }
    /* Borrado rápido de la clave. */
    chacha_block(block, counter++, nonce);
    memcpy(key, block, sizeof(key));
    memset(block, 0, sizeof(block));
    irq_restore(flags);
}

void random_init(void) {
    struct rtc_time t;
    memset(&t, 0, sizeof(t));
    rtc_read(&t);
    pool[0] = rdtsc();
    pool[1] = ((uint64_t)t.year << 40) | ((uint64_t)t.month << 32) | ((uint64_t)t.day << 24)
            | ((uint64_t)t.hour << 16) | ((uint64_t)t.minute << 8) | t.second;
    pool[2] = (uint64_t)(uintptr_t)&t;
    pool[3] = rdtsc();
    uint64_t flags = irq_save();
    reseed();
    irq_restore(flags);
}
