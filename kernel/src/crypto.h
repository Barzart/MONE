/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Criptografía del kernel: SHA-256, HMAC-SHA-256 y PBKDF2 (contraseñas). */
#ifndef MONE_CRYPTO_H
#define MONE_CRYPTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SHA256_SIZE 32

struct sha256 {
    uint32_t h[8];
    uint8_t buf[64];
    uint64_t len;
    size_t used;
};

void sha256_init(struct sha256 *s);
void sha256_update(struct sha256 *s, const void *data, size_t n);
void sha256_final(struct sha256 *s, uint8_t out[SHA256_SIZE]);
void sha256(const void *data, size_t n, uint8_t out[SHA256_SIZE]);

void hmac_sha256(const void *key, size_t key_len, const void *msg, size_t msg_len, uint8_t out[SHA256_SIZE]);

/* SHA-512 y SHA-384 (FIPS 180-4): para revisar firmas de certificados (sha512.c). */
#define SHA384_SIZE 48
#define SHA512_SIZE 64

struct sha512 {
    uint64_t h[8];
    uint8_t buf[128];
    uint64_t len;
    size_t used;
    size_t out_len;   /* 48 (SHA-384) o 64 (SHA-512). */
};

void sha512_init(struct sha512 *s);
void sha384_init(struct sha512 *s);
void sha512_update(struct sha512 *s, const void *data, size_t n);
void sha512_final(struct sha512 *s, uint8_t *out);   /* out_len bytes. */
void sha384(const void *data, size_t n, uint8_t out[SHA384_SIZE]);
void sha512(const void *data, size_t n, uint8_t out[SHA512_SIZE]);

/* PBKDF2-HMAC-SHA-256 (RFC 8018), una salida de out_len bytes. */
void pbkdf2_sha256(const void *password, size_t password_len, const void *salt, size_t salt_len,
                   uint32_t iterations, uint8_t *out, size_t out_len);

/* Compara sin que el tiempo dependa de dónde difieren (no da pistas). */
bool crypto_equal(const void *a, const void *b, size_t n);

/* Borra un secreto de la memoria (el compilador no puede quitarlo). */
void crypto_wipe(void *p, size_t n);

#endif
