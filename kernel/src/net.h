/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Red de MONE: tarjetas de red, Ethernet, ARP, IPv4, ICMP (ping), UDP y
 * DHCP. Un hilo del kernel ("red") revisa las tarjetas, atiende los
 * paquetes que llegan y lleva los relojes (DHCP, ARP).
 *
 * Seguridad: todo lo que llega de la red se trata como hostil. Cada
 * cabecera se mide antes de leerla, las sumas de control se comprueban,
 * los fragmentos IP se descartan y la tabla ARP no deja que una respuesta
 * que nadie pidió cambie una dirección ya conocida. */
#ifndef MONE_NET_H
#define MONE_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NET_MTU        1500
#define NET_FRAME_MAX  1518   /* Ethernet: 14 de cabecera + 1500 + 4 de CRC. */
#define NET_MAX_IFS    4

/* Direcciones IPv4 en el orden de la red guardadas en un uint32_t como
 * a.b.c.d -> (a << 24) | ... | d, es decir, en el orden "humano". Se
 * convierten al leer y escribir los paquetes. */
typedef uint32_t ip4_t;
#define IP4(a, b, c, d) (((ip4_t)(a) << 24) | ((ip4_t)(b) << 16) | ((ip4_t)(c) << 8) | (ip4_t)(d))

struct netif;

/* Lo que cada controlador de tarjeta (e1000...) ofrece a la red. */
struct netif_ops {
    /* Manda una trama Ethernet completa (sin CRC). false si la cola está llena. */
    bool (*send)(struct netif *nif, const void *frame, size_t len);
    /* Copia en buf la siguiente trama recibida y devuelve su largo, o 0 si
     * no hay ninguna. buf tiene NET_FRAME_MAX bytes. */
    size_t (*poll)(struct netif *nif, void *buf);
    /* ¿Hay cable (enlace)? */
    bool (*link_up)(struct netif *nif);
};

enum dhcp_state {
    DHCP_OFF,
    DHCP_SELECTING,   /* Mandó DISCOVER, espera ofertas. */
    DHCP_REQUESTING,  /* Mandó REQUEST, espera ACK. */
    DHCP_BOUND,       /* Tiene dirección. */
    DHCP_RENEWING,    /* Pide alargar el préstamo. */
};

struct netif {
    char name[8];          /* "red0" */
    const char *model;     /* "Intel 82540EM (e1000)" */
    uint8_t mac[6];
    const struct netif_ops *ops;
    void *driver;

    /* Configuración IPv4 (0 = sin dirección todavía). */
    ip4_t ip, mask, gateway, dns[2];
    bool link;

    /* DHCP. */
    enum dhcp_state dhcp;
    uint32_t dhcp_xid;
    ip4_t dhcp_offer, dhcp_server;
    uint64_t dhcp_next;       /* Pulso del próximo reintento o renovación. */
    uint32_t dhcp_tries;
    uint64_t lease_start, lease_secs;

    /* Estadísticas. */
    uint64_t rx_packets, tx_packets, rx_bytes, tx_bytes, rx_dropped;

    uint8_t txbuf[NET_FRAME_MAX];
};

/* Busca tarjetas de red, arranca el hilo "red" y pide dirección por DHCP. */
void net_init(void);

/* Lo llama cada controlador al encontrar una tarjeta. Devuelve la interfaz
 * (con nombre ya puesto) o NULL si no caben más. */
struct netif *net_register(const struct netif_ops *ops, void *driver, const char *model, const uint8_t mac[6]);

int net_if_count(void);
struct netif *net_if_get(int i);

/* "10.0.2.15" -> true y *out. Solo números (los nombres llegan con DNS). */
bool net_parse_ip(const char *s, ip4_t *out);
/* Escribe a.b.c.d en out (al menos 16 bytes). */
void net_format_ip(ip4_t ip, char *out);

/* Ping: manda un eco ICMP y espera la respuesta hasta timeout_ms.
 * Devuelve el tiempo de ida y vuelta en ms, o -1 si no hubo respuesta,
 * -2 si no hay red configurada. */
int net_ping(ip4_t dst, uint16_t seq, uint32_t timeout_ms, uint8_t *ttl_out);

/* UDP para el kernel. El manejador se llama desde el hilo de la red con el
 * candado de la red tomado: debe ser corto y puede llamar a net_udp_send_locked. */
typedef void (*udp_handler)(struct netif *nif, ip4_t src, uint16_t src_port,
                            ip4_t dst, uint16_t dst_port, const uint8_t *data, size_t len);
bool net_udp_listen(uint16_t port, udp_handler handler);
bool net_udp_send_locked(struct netif *nif, ip4_t dst, uint16_t src_port, uint16_t dst_port,
                         const void *data, size_t len);

/* Candado de la red, para dns.c y tcp.c. */
uint64_t net_lock_take(void);
void net_lock_release(uint64_t flags);
bool net_udp_listen_locked(uint16_t port, udp_handler handler);
void net_udp_unlisten_locked(uint16_t port);
/* Interfaz por la que se llega a dst (o NULL si no hay red). */
struct netif *net_route_locked(ip4_t dst);
bool net_ip_send_locked(struct netif *nif, ip4_t src, ip4_t dst, uint8_t proto,
                        const uint8_t *hdr, size_t hlen, const uint8_t *data, size_t dlen);

/* DNS (dns.c): convierte un nombre ("ejemplo.com") en dirección IPv4.
 * También acepta una IP escrita con números. Devuelve 0 o un error NET_E*. */
#define NET_ENONET    -1   /* No hay red o no hay servidor DNS. */
#define NET_ENOTFOUND -2   /* El nombre no existe. */
#define NET_ETIMEOUT  -3   /* Nadie contestó a tiempo. */
#define NET_EBADNAME  -4   /* El nombre tiene caracteres no válidos. */
#define NET_EREFUSED  -5   /* La otra computadora rechazó la conexión. */
#define NET_ERESET    -6   /* La conexión se cortó. */
#define NET_ENOMEM    -7
#define NET_ECLOSED   -8   /* La conexión ya está cerrada. */
int net_resolve(const char *name, ip4_t *out);
const char *net_resolve_error(int err);
void net_cmd_dns(const char *args);

/* TCP (tcp.c): conexiones de salida. Las funciones esperan (duermen) y no
 * se llaman con el candado tomado. MONE no acepta conexiones de fuera. */
struct tcp_conn;
struct tcp_conn *tcp_connect(ip4_t dst, uint16_t port, uint32_t timeout_ms, int *err);
/* Manda todo; devuelve len o un error NET_E*. */
int64_t tcp_write(struct tcp_conn *c, const void *data, size_t len);
/* Lee hasta len bytes: >0 leídos, 0 la otra parte terminó, <0 error. */
int64_t tcp_read(struct tcp_conn *c, void *buf, size_t len, uint32_t timeout_ms);
/* Sin esperar: empieza a conectar (luego tcp_status dice cómo va). */
struct tcp_conn *tcp_connect_start(ip4_t dst, uint16_t port, int *err);
#define TCP_ST_CONNECTING 1
#define TCP_ST_READABLE   2   /* Hay datos, o terminó (leer dará 0 o error). */
#define TCP_ST_WRITABLE   4
#define TCP_ST_ERROR      8
int tcp_status(struct tcp_conn *c);
int tcp_error(struct tcp_conn *c);
/* Pone en cola lo que quepa sin esperar: bytes aceptados o error. */
int64_t tcp_try_write(struct tcp_conn *c, const void *data, size_t len);
/* Manda el FIN pero sigue recibiendo (shutdown de Winsock). */
void tcp_shutdown_send(struct tcp_conn *c);
void tcp_local(struct tcp_conn *c, ip4_t *ip, uint16_t *port);
/* Cierra con cuidado (FIN); la memoria se libera sola después. */
void tcp_close(struct tcp_conn *c);
void tcp_input_locked(struct netif *nif, ip4_t src, const uint8_t *p, size_t len);
void tcp_tick_locked(uint64_t now);
void net_cmd_tcp(void);

/* HTTP (http.c): comando "descargar <url> [archivo]". */
void net_cmd_download(char *args);

/* Comandos de la consola. */
void net_cmd_info(void);
void net_cmd_ping(const char *args);

/* Utilidades compartidas por net.c y dhcp.c. */
static inline uint16_t net_get16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static inline uint32_t net_get32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static inline void net_put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline void net_put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

/* DHCP (dhcp.c), con el candado de la red tomado. */
void dhcp_start_locked(struct netif *nif);
void dhcp_tick_locked(struct netif *nif, uint64_t now);
void dhcp_init(void);

/* Lo que le toca a dhcp.c para configurar la interfaz. */
void net_configure_locked(struct netif *nif, ip4_t ip, ip4_t mask, ip4_t gw, ip4_t dns1, ip4_t dns2);

#endif
