/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Resultados de SHA-384/512, ChaCha20-Poly1305, AES-128-GCM y X25519 con
 * entradas fijas; prueba.py los compara con la biblioteca cryptography. */
#include "comun.h"
#include "aead.h"
#include "crypto.h"
#include "x25519.h"

int main(void) {
    uint8_t h[64];
    sha384("abc", 3, h);
    a_hex("sha384", h, 48);
    static uint8_t grande[1000];
    for (int i = 0; i < 1000; i++) grande[i] = (uint8_t)(i * 7);
    sha512(grande, 1000, h);
    a_hex("sha512", h, 64);
    uint8_t k[32], n[12], aad[20], pt[300], ct[300], tag[16], vuelta[300];
    for (int i = 0; i < 32; i++) k[i] = (uint8_t)i;
    for (int i = 0; i < 12; i++) n[i] = (uint8_t)(0x40 + i);
    for (int i = 0; i < 20; i++) aad[i] = (uint8_t)(0x80 + i);
    for (int i = 0; i < 300; i++) pt[i] = (uint8_t)(i * 3);
    struct aead a;
    for (int tipo = 0; tipo < 2; tipo++) {
        aead_init(&a, tipo ? AEAD_AES128_GCM : AEAD_CHACHA20_POLY1305, k);
        aead_seal(&a, n, aad, 20, pt, 300, ct, tag);
        a_hex(tipo ? "gcm_ct" : "cc_ct", ct, 300);
        a_hex(tipo ? "gcm_tag" : "cc_tag", tag, 16);
        printf("%s %d\n", tipo ? "gcm_abre" : "cc_abre", aead_open(&a, n, aad, 20, ct, 300, tag, vuelta) && !memcmp(vuelta, pt, 300));
        tag[3] ^= 1;
        printf("%s %d\n", tipo ? "gcm_alterado" : "cc_alterado", aead_open(&a, n, aad, 20, ct, 300, tag, vuelta));
    }
    uint8_t priv[32], pub[32], priv2[32], pub2[32], sec[32];
    for (int i = 0; i < 32; i++) { priv[i] = (uint8_t)(i + 1); priv2[i] = (uint8_t)(200 - i); }
    x25519_public(pub, priv);
    x25519_public(pub2, priv2);
    x25519(sec, priv, pub2);
    a_hex("x_pub", pub, 32);
    a_hex("x_secreto", sec, 32);
    return 0;
}
