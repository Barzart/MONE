/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Prueba del cifrado de WPA2 (kernel/src/wpa.c): lee órdenes de la entrada
 * (en hexadecimal) y escribe los resultados; prueba.py los compara con
 * hashlib y la biblioteca cryptography. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "aead.h"
#include "wpa.h"

static size_t unhex(const char *h, uint8_t *out) {
    size_t n = strlen(h) / 2;
    for (size_t i = 0; i < n; i++) sscanf(h + 2 * i, "%2hhx", &out[i]);
    return n;
}

static void hex(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) printf("%02x", p[i]);
}

int main(void) {
    static char line[20000], a[5][8000];
    static uint8_t x[5][4000], out[4000];
    while (fgets(line, sizeof(line), stdin)) {
        char cmd[16];
        int k = sscanf(line, "%15s %7999s %7999s %7999s %7999s %7999s", cmd, a[0], a[1], a[2], a[3], a[4]);
        size_t n[5] = { 0 };
        for (int i = 0; i < k - 1; i++) n[i] = strcmp(a[i], "-") == 0 ? 0 : unhex(a[i], x[i]);
        if (!strcmp(cmd, "sha1")) {
            sha1(x[0], n[0], out);
            hex(out, 20);
        } else if (!strcmp(cmd, "hmac")) {
            hmac_sha1(x[0], n[0], x[1], n[1], out);
            hex(out, 20);
        } else if (!strcmp(cmd, "pmk")) {
            if (wpa_pmk((char *)x[0], n[0], x[1], n[1], out)) hex(out, 32); else printf("FAIL");
        } else if (!strcmp(cmd, "prf")) {
            char label[200] = { 0 };
            memcpy(label, x[1], n[1]);
            size_t len = (size_t)strtoul(a[3], NULL, 10);
            wpa_prf(x[0], n[0], label, x[2], n[2], out, len);
            hex(out, len);
        } else if (!strcmp(cmd, "ptk")) {
            struct wpa_ptk p;
            wpa_ptk(x[0], x[1], x[2], x[3], x[4], &p);
            hex(p.kck, 16); hex(p.kek, 16); hex(p.tk, 16);
        } else if (!strcmp(cmd, "dec")) {
            uint32_t rk[44];
            aes128_expand(rk, x[0]);
            aes128_decrypt(rk, x[1], out);
            hex(out, 16);
        } else if (!strcmp(cmd, "unwrap")) {
            if (aes_unwrap(x[0], x[1], n[1], out)) hex(out, n[1] - 8); else printf("FAIL");
        } else if (!strcmp(cmd, "seal")) {
            uint32_t rk[44];
            aes128_expand(rk, x[0]);
            uint8_t mic[8];
            ccm_seal(rk, x[1], x[2], n[2], x[3], n[3], out, mic);
            hex(out, n[3]);
            hex(mic, 8);
        } else if (!strcmp(cmd, "open")) {
            uint32_t rk[44];
            aes128_expand(rk, x[0]);
            if (n[3] < 8) { printf("FAIL\n"); continue; }
            if (ccm_open(rk, x[1], x[2], n[2], x[3], n[3] - 8, x[3] + n[3] - 8, out)) {
                if (n[3] == 8) printf("-"); else hex(out, n[3] - 8);
            } else printf("FAIL");
        }
        printf("\n");
        fflush(stdout);
    }
    return 0;
}
