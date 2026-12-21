/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Certificados X.509 (x509.c): leerlos y revisar la cadena de confianza
 * de un servidor HTTPS. */
#ifndef MONE_X509_H
#define MONE_X509_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "pk.h"

/* Lector de DER (la codificación de los certificados). */
struct der {
    const uint8_t *p;
    size_t len;
};
/* Saca el siguiente elemento; debe tener la etiqueta tag. */
bool der_get(struct der *in, uint8_t tag, struct der *content);

enum x509_key { KEY_NONE, KEY_RSA, KEY_EC256, KEY_EC384 };

struct x509_cert {
    const uint8_t *tbs;        /* La parte firmada (con su cabecera). */
    size_t tbs_len;
    struct der sig_alg;        /* Algoritmo de la firma (contenido). */
    struct der sig;            /* Firma (sin el byte de bits sobrantes). */
    struct der issuer, subject;/* Nombres (contenido). */
    uint64_t not_before, not_after;   /* AAAAMMDDhhmmss */
    int version;               /* 1 o 3 */
    enum x509_key key;
    struct der rsa_n, rsa_e;   /* RSA */
    struct der ec_point;       /* EC: 04 || x || y */
    bool has_bc, ca;
    int path_len;              /* -1: sin límite */
    bool has_ku;
    uint16_t ku;               /* bit 0 = digitalSignature (0x8000) ... */
    bool has_eku, eku_server;
    bool has_san;
    struct der san;            /* GeneralNames (contenido). */
    bool has_nc;
    struct der nc;             /* NameConstraints (contenido). */
};

#define KU_DIGITAL_SIGNATURE 0x8000
#define KU_KEY_CERT_SIGN     0x0400

enum x509_err {
    X509_OK = 0,
    X509_EPARSE = -1,
    X509_EEXPIRED = -2,
    X509_ENOTYET = -3,
    X509_ENAME = -4,
    X509_EUNTRUSTED = -5,
    X509_EWEAK = -6,
    X509_ECONSTRAINT = -7,
    X509_ENOROOTS = -8,
};

bool x509_parse(const uint8_t *der, size_t len, struct x509_cert *c);

/* Revisa la cadena que mandó el servidor (certs[0] es el suyo) contra las
 * autoridades de confianza (roots, ya leídas). host: nombre pedido, o la IP
 * en texto si se pidió por número. now: AAAAMMDDhhmmss. */
int x509_verify_chain(const struct x509_cert *certs, int count, const struct x509_cert *roots, int root_count,
                      const char *host, uint64_t now);

/* Revisa una firma hecha con la clave del certificado. scheme: número de
 * TLS (0x0403 ecdsa_secp256r1_sha256, 0x0804 rsa_pss_rsae_sha256...). */
bool x509_verify_tls(const struct x509_cert *c, uint16_t scheme, const uint8_t *msg, size_t len,
                     const uint8_t *sig, size_t sig_len);

const char *x509_error_text(int err);

#endif
