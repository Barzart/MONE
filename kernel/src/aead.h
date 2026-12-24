/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Cifrado autenticado para TLS 1.3 (aead.c): ChaCha20-Poly1305 (RFC 8439)
 * y AES-128-GCM (NIST SP 800-38D). */
#ifndef MONE_AEAD_H
#define MONE_AEAD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AEAD_TAG 16
#define AEAD_NONCE 12

enum aead_kind { AEAD_CHACHA20_POLY1305, AEAD_AES128_GCM };

struct aead {
    enum aead_kind kind;
    uint8_t key[32];
    uint32_t aes_rk[44];    /* AES: claves de cada vuelta. */
    uint64_t gcm_h[2];      /* AES-GCM: H = AES(0). */
};

/* key: 32 bytes (ChaCha20) o 16 (AES-128). */
void aead_init(struct aead *a, enum aead_kind kind, const uint8_t *key);
/* Cifra len bytes (in y out pueden ser el mismo búfer) y escribe la etiqueta. */
void aead_seal(const struct aead *a, const uint8_t nonce[AEAD_NONCE], const uint8_t *aad, size_t aad_len,
               const uint8_t *in, size_t len, uint8_t *out, uint8_t tag[AEAD_TAG]);
/* Revisa la etiqueta y descifra; false (y nada descifrado) si no cuadra. */
bool aead_open(const struct aead *a, const uint8_t nonce[AEAD_NONCE], const uint8_t *aad, size_t aad_len,
               const uint8_t *in, size_t len, const uint8_t tag[AEAD_TAG], uint8_t *out);
void aead_wipe(struct aead *a);

/* AES-128 de un bloque (lo usa también el wifi: CCMP y AES Key Wrap).
 * Sin tablas: no tarda distinto según la clave. */
void aes128_expand(uint32_t rk[44], const uint8_t key[16]);
void aes128_encrypt(const uint32_t rk[44], const uint8_t in[16], uint8_t out[16]);

/* El bloque de ChaCha20 (también para pruebas). */
void chacha20_xor(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12],
                  const uint8_t *in, uint8_t *out, size_t len);

#endif
