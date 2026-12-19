/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Números aleatorios del kernel, buenos para criptografía (ChaCha20).
 * La semilla sale de RDSEED/RDRAND si el procesador las tiene, del reloj y
 * del momento exacto en que llegan las interrupciones. */
#ifndef MONE_RANDOM_H
#define MONE_RANDOM_H

#include <stddef.h>
#include <stdint.h>

void random_init(void);
/* Mezcla un dato poco predecible (por ejemplo, el contador del procesador
 * en una interrupción). Es rápida: se puede llamar en cada interrupción. */
void random_add_entropy(uint64_t value);
void random_bytes(void *out, size_t len);

#endif
