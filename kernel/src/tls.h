/* SPDX-License-Identifier: GPL-2.0-or-later */
/* TLS 1.3 (RFC 8446), solo cliente: la parte "segura" de HTTPS (tls.c). */
#ifndef MONE_TLS_H
#define MONE_TLS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "x509.h"

/* Cómo hablar con el otro lado (una conexión TCP, o un socket en las pruebas). */
struct tls_io {
    void *ctx;
    /* Lee hasta len bytes; espera hasta timeout_ms. >0 bytes, 0 = cerró,
     * TLS_ETIMEOUT si no llegó nada a tiempo, otro <0 si falló. */
    int64_t (*read)(void *ctx, void *buf, size_t len, uint32_t timeout_ms);
    /* Manda todo; <0 si falla. */
    int64_t (*write)(void *ctx, const void *buf, size_t len);
    /* Opcional: si dos hilos pueden escribir a la vez, un candado para
     * que los registros salgan enteros y en orden. */
    void (*lock)(void *ctx);
    void (*unlock)(void *ctx);
};

enum tls_err {
    TLS_ENOMEM = -40,
    TLS_EIO = -41,        /* La conexión falló o se cortó. */
    TLS_ETIMEOUT = -42,
    TLS_EPROTO = -43,     /* El servidor mandó algo que TLS no permite. */
    TLS_EOLD = -44,       /* El servidor no habla TLS 1.3. */
    TLS_EGROUP = -45,     /* El servidor quiere otra curva (no X25519). */
    TLS_ECERT = -46,      /* Certificado rechazado (ver tls_cert_error). */
    TLS_ESIG = -47,       /* La firma del servidor no cuadra. */
    TLS_EALERT = -48,     /* El servidor avisó de un error. */
    TLS_EMAC = -49,       /* Un registro llegó alterado. */
    TLS_ETRUNC = -50,     /* Se cortó sin el aviso de cierre (posible ataque). */
};

struct tls;

/* Hace el saludo completo y revisa el certificado. host: el nombre pedido
 * (o la IP en texto); now: AAAAMMDDhhmmss. Devuelve NULL y el error en
 * *err; si fue por el certificado, *cert_err dice por qué (X509_*). */
struct tls *tls_connect(const struct tls_io *io, const char *host, uint64_t now,
                        const struct x509_cert *roots, int root_count, int *err, int *cert_err);
/* Como tcp_read: >0 bytes, 0 = el servidor cerró bien, <0 error. */
int64_t tls_read(struct tls *t, void *buf, size_t len, uint32_t timeout_ms);
int64_t tls_write(struct tls *t, const void *buf, size_t len);
/* Manda el aviso de cierre y libera (no cierra la conexión de abajo). */
void tls_close(struct tls *t);

/* El ctx que se pasó en tls_io. */
void *tls_io_ctx(const struct tls *t);

/* ¿Hay datos descifrados esperando (o el cierre)? */
bool tls_pending(const struct tls *t);

/* Para mostrar: "TLS 1.3, ChaCha20-Poly1305" */
const char *tls_cipher_name(const struct tls *t);
const char *tls_error_text(int err, int cert_err);

#endif
