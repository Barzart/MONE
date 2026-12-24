/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Las redes wifi guardadas, como texto: una por línea,
 *
 *     <nombre de la red en hexadecimal> <clave en hexadecimal | abierta>
 *
 * La clave es la PMK de WPA2 (32 bytes que salen de la contraseña y el
 * nombre de la red con PBKDF2): sirve para entrar a esa red, pero no deja
 * saber la contraseña, que la gente suele repetir en otros sitios. El
 * archivo (/configuracion/wifi.txt) solo lo lee el kernel.
 *
 * Aquí solo se lee y se escribe el texto, sin tocar discos, para poder
 * probarlo en la PC de desarrollo (pruebas/red/wifisave.c). */
#ifndef MONE_WIFISAVE_H
#define MONE_WIFISAVE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WIFI_SAVED_MAX 32

struct wifi_saved {
    uint8_t ssid[32];
    uint8_t ssid_len;       /* 1..32 */
    bool open;              /* Red abierta (sin clave). */
    uint8_t pmk[32];
};

/* Lee el texto. Las líneas que no se entienden se saltan. Devuelve cuántas
 * redes leyó (como mucho max); una red repetida queda una sola vez, con la
 * última clave. */
int wifisave_parse(const char *data, size_t size, struct wifi_saved *out, int max);

/* Escribe el texto. Devuelve los bytes escritos, o 0 si no cabe. */
size_t wifisave_format(const struct wifi_saved *list, int count, char *buf, size_t cap);

/* Cabe en wifisave_format para WIFI_SAVED_MAX redes. */
#define WIFI_SAVED_TEXT_MAX (64 + WIFI_SAVED_MAX * (64 + 1 + 64 + 1))

#endif
