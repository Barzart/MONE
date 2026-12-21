/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Revisa firmas RSA y ECDSA que manda prueba.py, una por línea:
 *   pkcs1|pss|ec256|ec384 <bits del resumen> <hex> <hex> <hex>
 * El mensaje firmado es siempre "mensaje". Escribe 1 o 0 por línea. */
#include "comun.h"
#include "pk.h"

static char linea[40000];
static uint8_t a[5000], b[5000], c[5000];

int main(void) {
    while (fgets(linea, sizeof(linea), stdin)) {
        char *campo[5];
        int n = 0;
        for (char *q = strtok(linea, " \n"); q && n < 5; q = strtok(NULL, " \n")) campo[n++] = q;
        if (n != 5) return 2;
        size_t la = de_hex(campo[2], a), lb = de_hex(campo[3], b), lc = de_hex(campo[4], c);
        int bits = atoi(campo[1]);
        enum hash_alg h = bits == 256 ? HASH_SHA256 : bits == 384 ? HASH_SHA384 : HASH_SHA512;
        uint8_t d[64];
        hash_data(h, "mensaje", 7, d);
        int ok;
        if (!strcmp(campo[0], "pkcs1") || !strcmp(campo[0], "pss")) {
            struct rsa_key k = { a, la, b, lb };
            ok = !strcmp(campo[0], "pss") ? rsa_verify_pss(&k, h, d, c, lc) : rsa_verify_pkcs1(&k, h, d, c, lc);
        } else {
            ok = ecdsa_verify(!strcmp(campo[0], "ec256") ? EC_P256 : EC_P384, a, la, d, hash_len(h), b, lb, c, lc);
        }
        printf("%d\n", ok);
    }
    return 0;
}
