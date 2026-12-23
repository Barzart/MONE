/* SPDX-License-Identifier: GPL-2.0-or-later */
/* El cifrado del wifi con WPA2-Personal (IEEE 802.11i, "RSN"): lo que se
 * necesita para convertir la contraseña de la red en claves, revisar el
 * saludo de 4 pasos y cifrar cada trama con CCMP (AES-CCM).
 *
 * WPA2 usa SHA-1 en HMAC y PBKDF2: ahí SHA-1 sigue siendo seguro (no
 * depende de que no haya colisiones). */
#ifndef MONE_WPA_H
#define MONE_WPA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SHA1_SIZE 20

void sha1(const void *data, size_t n, uint8_t out[SHA1_SIZE]);
void hmac_sha1(const void *key, size_t key_len, const void *msg, size_t msg_len, uint8_t out[SHA1_SIZE]);

/* PMK = PBKDF2-HMAC-SHA1(contraseña, SSID, 4096 vueltas, 32 bytes).
 * La contraseña de WPA2 tiene de 8 a 63 caracteres; el SSID hasta 32 bytes.
 * false si los largos no valen. */
bool wpa_pmk(const char *pass, size_t pass_len, const uint8_t *ssid, size_t ssid_len, uint8_t pmk[32]);

/* PRF de 802.11i: HMAC-SHA1(K, etiqueta || 0 || datos || i), i = 0, 1... */
void wpa_prf(const uint8_t *key, size_t key_len, const char *label, const uint8_t *data, size_t data_len,
             uint8_t *out, size_t out_len);

/* Claves de la conexión (PTK) para CCMP: KCK (revisa los mensajes del
 * saludo), KEK (descifra la clave de grupo) y TK (cifra las tramas). */
struct wpa_ptk {
    uint8_t kck[16], kek[16], tk[16];
};
void wpa_ptk(const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6], const uint8_t anonce[32],
             const uint8_t snonce[32], struct wpa_ptk *ptk);

/* MIC de un mensaje EAPOL-Key (versión 2: HMAC-SHA1 cortado a 16 bytes). */
void wpa_eapol_mic(const uint8_t kck[16], const uint8_t *msg, size_t len, uint8_t mic[16]);

/* AES Key Wrap (RFC 3394) al revés: len múltiplo de 8 y de al menos 24.
 * Escribe len - 8 bytes; false (y nada escrito) si el resultado no cuadra. */
bool aes_unwrap(const uint8_t kek[16], const uint8_t *in, size_t len, uint8_t *out);

/* AES-128 descifrar un bloque (para aes_unwrap; también en pruebas). */
void aes128_decrypt(const uint32_t rk[44], const uint8_t in[16], uint8_t out[16]);

/* AES-CCM como lo usa CCMP: nonce de 13 bytes, MIC de 8, largo en 2 bytes.
 * in y out pueden ser el mismo búfer. */
#define CCMP_MIC 8
void ccm_seal(const uint32_t rk[44], const uint8_t nonce[13], const uint8_t *aad, size_t aad_len,
              const uint8_t *in, size_t len, uint8_t *out, uint8_t mic[CCMP_MIC]);
/* Revisa el MIC sin tardar distinto según dónde falle; false: nada descifrado. */
bool ccm_open(const uint32_t rk[44], const uint8_t nonce[13], const uint8_t *aad, size_t aad_len,
              const uint8_t *in, size_t len, const uint8_t mic[CCMP_MIC], uint8_t *out);

#endif
