/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Autoridades de confianza para HTTPS (certstore.c). */
#ifndef MONE_CERTSTORE_H
#define MONE_CERTSTORE_H

#include <stdint.h>
#include "x509.h"

#define CERTS_DIR "/sistema/certificados"

/* Las autoridades de los .der de /sistema/certificados (se leen la primera vez). */
int certs_roots(const struct x509_cert **out);
/* Fecha y hora para revisar certificados: AAAAMMDDhhmmss (0 si no hay reloj). */
uint64_t certs_now(void);

#endif
