/* SPDX-License-Identifier: GPL-2.0-or-later */
/* mutar <raices.der> <vueltas> <AAAAMMDDhhmmss> <cadena.der>...: cambia bytes al azar de
 * cadenas buenas y las revisa (con AddressSanitizer): nada debe leer fuera
 * de su lugar, y ninguna cadena cambiada debe pasar. */
#include "comun.h"
#include <stdbool.h>
#include "x509.h"

int main(int argc, char **argv) {
    size_t rn;
    uint8_t *r = leer_archivo(argv[1], &rn);
    struct x509_cert raices[4];
    int nr = 0;
    struct der in = { r, rn };
    while (in.len > 0 && nr < 4) {
        const uint8_t *s = in.p;
        struct der x;
        if (!der_get(&in, 0x30, &x)) break;
        if (x509_parse(s, (size_t)(in.p - s), &raices[nr])) nr++;
    }
    int vueltas = atoi(argv[2]);
    srand(12345);
    int aceptadas = 0;
    uint64_t ahora = strtoull(argv[3], NULL, 10);
    for (int f = 4; f < argc; f++) {
        size_t n;
        uint8_t *orig = leer_archivo(argv[f], &n);
        for (int v = 0; v < vueltas; v++) {
            uint8_t *b = malloc(n);
            memcpy(b, orig, n);
            int cambios = 1 + rand() % 4;
            for (int m = 0; m < cambios; m++) {
                size_t pos = (size_t)rand() % n;
                switch (rand() % 3) {
                case 0: b[pos] = (uint8_t)rand(); break;
                case 1: b[pos] ^= (uint8_t)(1 << (rand() % 8)); break;
                default: b[pos] = (rand() & 1) ? 0xff : 0x80; break;
                }
            }
            size_t largo = rand() % 5 == 0 ? (size_t)rand() % n : n;
            if (memcmp(b, orig, largo) == 0 && largo == n) { free(b); continue; }
            struct x509_cert c[4];
            uint8_t *copias[4];
            int nc = 0;
            bool roto = false;
            struct der d = { b, largo };
            while (d.len > 0 && nc < 4) {
                const uint8_t *s = d.p;
                struct der x;
                if (!der_get(&d, 0x30, &x)) break;
                size_t l = (size_t)(d.p - s);
                copias[nc] = malloc(l);   /* Copia justa: ASan ve cualquier lectura de más. */
                memcpy(copias[nc], s, l);
                if (!x509_parse(copias[nc], l, &c[nc])) {
                    free(copias[nc]);
                    roto = true;   /* Como en TLS: un certificado ilegible tumba toda la cadena. */
                    break;
                }
                nc++;
            }
            if (!roto && nc > 0 && x509_verify_chain(c, nc, raices, nr, "10.0.2.101", ahora) == 0) aceptadas++;
            for (int i = 0; i < nc; i++) free(copias[i]);
            free(b);
        }
        free(orig);
    }
    printf("%d\n", aceptadas);
    free(r);
    return 0;
}
