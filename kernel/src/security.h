/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Protecciones del procesador y del kernel contra ataques (etapa 7b). */
#ifndef MONE_SECURITY_H
#define MONE_SECURITY_H

#include <stdbool.h>
#include <stdint.h>

/* Elige el valor secreto que protege las pilas del kernel. La llama kmain
 * antes que nada (kmain no lleva protección de pila: su marco ya existía). */
void security_early_init(void);

/* Activa SMEP, SMAP y UMIP si el procesador las tiene. Después de vmm_init
 * y antes del primer programa. */
void security_init(void);

/* 1 si SMAP está activa: las copias desde y hacia los programas abren el
 * acceso un instante con stac/clac (ver usercopy.S). */
extern uint8_t smap_active;

/* Resumen para el comando "seguridad". */
bool security_smep(void);
bool security_smap(void);
bool security_umip(void);

#endif
