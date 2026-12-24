/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Prueba en la PC de desarrollo el archivo de redes wifi guardadas
 * (kernel/src/wifisave.c): ida y vuelta, líneas rotas y basura al azar. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wifisave.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FALLA: " __VA_ARGS__); printf("\n"); } } while (0)

static struct wifi_saved make(const char *ssid, int seed, int open) {
    struct wifi_saved e;
    memset(&e, 0, sizeof(e));
    e.ssid_len = (uint8_t)strlen(ssid);
    memcpy(e.ssid, ssid, e.ssid_len);
    e.open = open;
    if (!open) for (int i = 0; i < 32; i++) e.pmk[i] = (uint8_t)(seed * 31 + i * 7);
    return e;
}

static int same(const struct wifi_saved *a, const struct wifi_saved *b) {
    return a->ssid_len == b->ssid_len && memcmp(a->ssid, b->ssid, a->ssid_len) == 0 && a->open == b->open &&
           (a->open || memcmp(a->pmk, b->pmk, 32) == 0);
}

int main(void) {
    static char buf[WIFI_SAVED_TEXT_MAX];
    struct wifi_saved in[WIFI_SAVED_MAX], out[WIFI_SAVED_MAX];

    /* 1. Ida y vuelta, con nombres raros (espacios, comillas, bytes 0 y 0xff, 32 bytes). */
    in[0] = make("Casa", 1, 0);
    in[1] = make("Cafe libre", 2, 1);
    in[2] = make("\"comillas\" # y espacio ", 3, 0);
    in[3] = make("12345678901234567890123456789012", 4, 0);
    in[4] = make("x", 5, 0);
    in[4].ssid[0] = 0; in[4].ssid_len = 3; in[4].ssid[1] = 0xff; in[4].ssid[2] = '\n';
    size_t n = wifisave_format(in, 5, buf, sizeof(buf));
    CHECK(n > 0, "no escribio");
    int got = wifisave_parse(buf, n, out, WIFI_SAVED_MAX);
    CHECK(got == 5, "leyo %d redes en vez de 5", got);
    for (int i = 0; i < 5 && i < got; i++) CHECK(same(&in[i], &out[i]), "la red %d cambio", i);

    /* 2. 32 redes de 32 bytes caben en WIFI_SAVED_TEXT_MAX; con menos espacio, 0. */
    for (int i = 0; i < WIFI_SAVED_MAX; i++) {
        char name[33];
        snprintf(name, sizeof(name), "%032d", i);
        in[i] = make(name, i, i % 5 == 0);
    }
    n = wifisave_format(in, WIFI_SAVED_MAX, buf, sizeof(buf));
    CHECK(n > 0, "32 redes no cupieron");
    got = wifisave_parse(buf, n, out, WIFI_SAVED_MAX);
    CHECK(got == WIFI_SAVED_MAX, "leyo %d de 32", got);
    for (int i = 0; i < got; i++) CHECK(same(&in[i], &out[i]), "la red %d de 32 cambio", i);
    CHECK(wifisave_format(in, WIFI_SAVED_MAX, buf, 500) == 0, "escribio en un lugar muy chico");
    /* max se respeta. */
    got = wifisave_parse(buf, n, out, 3);
    CHECK(got == 3, "no respeto max (%d)", got);

    /* 3. Líneas rotas: se saltan sin romper las buenas. */
    const char *bad =
        "# comentario\r\n"
        "\n"
        "436173 abierta\r\n"                           /* buena: "Cas", abierta */
        "43617 abierta\n"                              /* nombre impar */
        "zz abierta\n"                                 /* no es hex */
        "4361 Abierta\n"                               /* mayúscula */
        "4361 abiertax\n"
        "4361 0011\n"                                  /* clave corta */
        "4361 " "00112233445566778899aabbccddeeff00112233445566778899aabbccddeefg\n"  /* g */
        " 4361 abierta\n"                              /* empieza con espacio */
        "4361\n"                                       /* sin clave */
        "4361 \n"
        "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff00 abierta\n"  /* 33 bytes */
        "4142 00112233445566778899AABBCCDDEEFF00112233445566778899aabbccddeeff\n"     /* buena */
        "436173 0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20";    /* repite "Cas", sin \n */
    got = wifisave_parse(bad, strlen(bad), out, WIFI_SAVED_MAX);
    CHECK(got == 2, "leyo %d redes de las lineas rotas (esperaba 2)", got);
    if (got == 2) {
        CHECK(out[0].ssid_len == 3 && memcmp(out[0].ssid, "Cas", 3) == 0 && !out[0].open && out[0].pmk[0] == 1 &&
              out[0].pmk[31] == 0x20, "la repetida no quedo con la ultima clave");
        CHECK(out[1].ssid_len == 2 && out[1].pmk[10] == 0xaa, "la de mayusculas en hex salio mal");
    }

    /* 4. Basura al azar: nunca escribe fuera ni deja nombres de largo raro. */
    srand(1234);
    static char junk[4096];
    for (int t = 0; t < 20000; t++) {
        size_t len = (size_t)(rand() % sizeof(junk));
        for (size_t i = 0; i < len; i++) {
            int r = rand() % 10;
            junk[i] = r < 6 ? "0123456789abcdef"[rand() % 16] : r < 8 ? ' ' : r < 9 ? '\n' : (char)rand();
        }
        struct wifi_saved few[4];
        got = wifisave_parse(junk, len, few, 4);
        CHECK(got >= 0 && got <= 4, "devolvio %d", got);
        for (int i = 0; i < got; i++) CHECK(few[i].ssid_len >= 1 && few[i].ssid_len <= 32, "largo %d", few[i].ssid_len);
        if (fails > 20) break;
    }

    if (fails) {
        printf("%d pruebas del archivo de redes wifi fallaron.\n", fails);
        return 1;
    }
    printf("Todas las pruebas del archivo de redes wifi salieron bien.\n");
    return 0;
}
