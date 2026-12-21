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

/* TLS sobre una conexión TCP del kernel, con las autoridades de MONE.
 * lock/unlock: opcionales (ver struct tls_io). */
struct tcp_conn;
struct tls;
struct tls *tls_over_tcp(struct tcp_conn *c, const char *host, void (*lock)(void *), void (*unlock)(void *),
                         void *lock_ctx, int *err, int *cert_err);
/* Cierra lo que abrió tls_over_tcp (no la conexión TCP). */
void tls_over_tcp_close(struct tls *t);

#endif
