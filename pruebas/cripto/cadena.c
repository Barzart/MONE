/* SPDX-License-Identifier: GPL-2.0-or-later */
/* cadena <raices.der> <cadena.der> <sitio> <AAAAMMDDhhmmss>: revisa la
 * cadena de certificados y escribe el resultado (0 = buena, X509_*). */
#include "comun.h"
#include "x509.h"

static int leer(const char *archivo, struct x509_cert *out, int max) {
    size_t n;
    uint8_t *b = leer_archivo(archivo, &n);
    struct der in = { b, n };
    int c = 0;
    while (in.len > 0 && c < max) {
        const uint8_t *s = in.p;
        struct der x;
        if (!der_get(&in, 0x30, &x)) return -1;
        if (!x509_parse(s, (size_t)(in.p - s), &out[c++])) return -1;
    }
    return c;
}

static struct x509_cert raices[400], cadena[10];

int main(int argc, char **argv) {
    if (argc == 2) {   /* Solo leer: ¿se entienden todas? */
        int n = leer(argv[1], raices, 400);
        printf("%d\n", n);
        return n < 0;
    }
    int nr = leer(argv[1], raices, 400), nc = leer(argv[2], cadena, 10);
    if (nr < 0 || nc < 0) { printf("ilegible\n"); return 0; }
    printf("%d\n", x509_verify_chain(cadena, nc, raices, nr, argv[3], strtoull(argv[4], NULL, 10)));
    return 0;
}
