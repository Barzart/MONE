/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Wifi (IEEE 802.11) sin depender de la tarjeta: buscar redes, unirse
 * (autenticación abierta y asociación), el saludo de 4 pasos de
 * WPA2-Personal y el cifrado CCMP de cada trama (en wpa.c). Para el resto
 * de MONE una tarjeta wifi es una interfaz de red más (red0, red1...): las
 * tramas Ethernet se convierten a tramas 802.11 y al revés.
 *
 * El controlador de cada tarjeta solo mueve tramas 802.11 completas (sin
 * CRC), cambia de canal y busca redes; todo lo demás pasa aquí, siempre en
 * el hilo de la red. */
#ifndef MONE_WIFI_H
#define MONE_WIFI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct wifi;

struct wifi_ops {
    /* Manda una trama 802.11 completa. false si la cola está llena. */
    bool (*tx)(void *drv, const uint8_t *frame, size_t len);
    /* Empieza a buscar redes en todos los canales; lo que oiga (balizas y
     * respuestas) lo entrega con wifi_rx. */
    bool (*scan)(void *drv);
    /* Se queda en el canal de la red elegida. */
    bool (*set_channel)(void *drv, int channel);
    /* Entrega lo recibido llamando a wifi_rx (lo llama el hilo de la red). */
    void (*poll)(void *drv);
    /* Opcional: avisos al firmware al unirse (aid != 0) o separarse (aid = 0). */
    void (*joined)(void *drv, const uint8_t bssid[6], int channel, uint16_t aid);
};

#define WIFI_MAX_BSS 48
#define WIFI_SSID_MAX 32

enum wifi_security { WIFI_OPEN, WIFI_WPA2, WIFI_UNSUPPORTED };

/* Una red encontrada. */
struct wifi_bss {
    uint8_t bssid[6];
    uint8_t ssid[WIFI_SSID_MAX];
    uint8_t ssid_len;
    int channel;
    int rssi;               /* dBm */
    enum wifi_security security;
    uint8_t rsn_ie[64];     /* Tal cual lo anuncia (se compara en el mensaje 3). */
    uint8_t rsn_ie_len;
    uint64_t seen;          /* Pulso en que se oyó por última vez. */
};

enum wifi_state {
    WIFI_IDLE,          /* Sin conexión. */
    WIFI_SCANNING,
    WIFI_AUTHENTICATING,
    WIFI_ASSOCIATING,
    WIFI_HANDSHAKE,     /* Saludo de 4 pasos. */
    WIFI_CONNECTED,
};

/* Por qué terminó la última conexión (para mensajes claros). */
enum wifi_result {
    WIFI_OK,
    WIFI_ERR_NOT_FOUND,     /* No se encontró la red. */
    WIFI_ERR_TIMEOUT,       /* La red no contestó. */
    WIFI_ERR_REFUSED,       /* La red no nos dejó entrar. */
    WIFI_ERR_PASSWORD,      /* El saludo falló: casi siempre, contraseña mal. */
    WIFI_ERR_UNSUPPORTED,   /* Seguridad que MONE no maneja (WEP, WPA1, WPA3, empresa). */
    WIFI_ERR_LOST,          /* Se perdió la conexión. */
};

/* Lo llama el controlador al encontrar una tarjeta: registra la interfaz
 * de red. NULL si no cupo. */
struct wifi *wifi_register(const struct wifi_ops *ops, void *drv, const char *model, const uint8_t mac[6]);

/* El controlador entrega cada trama 802.11 recibida (sin CRC). */
void wifi_rx(struct wifi *w, const uint8_t *frame, size_t len, int channel, int rssi);
/* El controlador avisa que terminó de buscar. */
void wifi_scan_done(struct wifi *w);

/* Para los comandos (cualquier hilo). */
int wifi_count(void);
struct wifi *wifi_get(int index);
const char *wifi_name(struct wifi *w);
/* false si está conectada (o conectándose): buscar cambia de canal. */
bool wifi_start_scan(struct wifi *w);
int wifi_results(struct wifi *w, struct wifi_bss *out, int max);
/* Conecta a la red "ssid" (pass = NULL o "" para una red abierta). Calcula
 * la clave con la contraseña antes de volver (tarda un momento). */
enum wifi_result wifi_connect(struct wifi *w, const uint8_t *ssid, size_t ssid_len, const char *pass);
/* Igual, con la clave ya calculada (wpa_pmk), por ejemplo una red guardada.
 * pmk = NULL para una red abierta. */
enum wifi_result wifi_connect_pmk(struct wifi *w, const uint8_t *ssid, size_t ssid_len, const uint8_t pmk[32]);
void wifi_disconnect(struct wifi *w);
/* La red a la que está conectada (false si no lo está). */
bool wifi_current(struct wifi *w, struct wifi_bss *out);
enum wifi_state wifi_state(struct wifi *w, enum wifi_result *last);
const char *wifi_result_text(enum wifi_result r);

#endif
