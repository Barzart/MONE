/* SPDX-License-Identifier: GPL-2.0-or-later */
/* X25519 (RFC 7748): el acuerdo de claves de TLS 1.3. */
#ifndef MONE_X25519_H
#define MONE_X25519_H

#include <stdbool.h>
#include <stdint.h>

/* out = scalar * point. */
void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);
/* Clave pública a partir de la privada (32 bytes al azar). */
void x25519_public(uint8_t pub[32], const uint8_t priv[32]);

#endif
