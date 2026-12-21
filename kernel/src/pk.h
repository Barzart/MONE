/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Revisar firmas de clave pública (pk.c): RSA (PKCS #1 v1.5 y PSS) y
 * ECDSA (P-256 y P-384). Solo verifica: MONE no firma nada con estas. */
#ifndef MONE_PK_H
#define MONE_PK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum hash_alg { HASH_SHA256, HASH_SHA384, HASH_SHA512 };
enum ec_curve { EC_P256, EC_P384 };

size_t hash_len(enum hash_alg h);
void hash_data(enum hash_alg h, const void *data, size_t len, uint8_t *out);

/* Clave RSA: módulo y exponente en bytes (big endian, como en el certificado). */
struct rsa_key {
    const uint8_t *n;
    size_t n_len;
    const uint8_t *e;
    size_t e_len;
};

/* "digest" es el resumen (hash) de lo firmado. */
bool rsa_verify_pkcs1(const struct rsa_key *k, enum hash_alg h, const uint8_t *digest,
                      const uint8_t *sig, size_t sig_len);
bool rsa_verify_pss(const struct rsa_key *k, enum hash_alg h, const uint8_t *digest,
                    const uint8_t *sig, size_t sig_len);

/* Clave EC: el punto sin comprimir (04 || x || y). r y s: enteros en bytes
 * (big endian, pueden traer ceros delante). */
bool ecdsa_verify(enum ec_curve c, const uint8_t *point, size_t point_len, const uint8_t *digest,
                  size_t digest_len, const uint8_t *r, size_t r_len, const uint8_t *s, size_t s_len);

/* Tamaño en bits del módulo RSA (0 si no es válido). */
size_t rsa_bits(const struct rsa_key *k);

#endif
