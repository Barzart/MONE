/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Pila de red de MONE: Ethernet, ARP, IPv4, ICMP y UDP (ver net.h).
 *
 * Todo pasa con un solo candado (net_lock): el hilo "red" lo toma para
 * revisar las tarjetas y atender lo que llega, y quien manda algo (ping,
 * DHCP) también. Así los controladores no necesitan candado propio.
 * Las tarjetas se revisan cada pulso del reloj (10 ms); las interrupciones
 * (MSI) vendrán con más controladores. */
#include "net.h"
#include "console.h"
#include "netdrv.h"
#include "random.h"
#include "sched.h"
#include "spinlock.h"
#include "timer.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);

#define ETH_HDR     14
#define ETH_IPV4    0x0800
#define ETH_ARP     0x0806
#define IP_HDR      20
#define IP_ICMP     1
#define IP_TCP      6
#define IP_UDP      17
#define UDP_HDR     8

#define ARP_ENTRIES 16
#define ARP_TTL_S   300   /* Una dirección aprendida se vuelve a preguntar a los 5 minutos. */
#define ARP_WAIT_S  3     /* Sin respuesta en 3 s: se olvida (y el paquete en espera). */

#define UDP_LISTENERS 160   /* DHCP, DNS y los sockets UDP de los programas. */
#define ICMP_REPLIES_PER_S 50  /* Respuestas de ping por segundo como máximo. */

static struct spinlock net_lock;
static struct netif *ifs[NET_MAX_IFS];
static int if_count;
static uint16_t ip_ident;

enum arp_state { ARP_FREE, ARP_PENDING, ARP_OK };

struct arp_entry {
    enum arp_state state;
    struct netif *nif;
    ip4_t ip;
    uint8_t mac[6];
    uint64_t time;               /* Pulso en que se pidió o se aprendió. */
    /* Un paquete IP espera a que llegue la respuesta. */
    uint16_t pending_len;
    uint8_t pending[NET_MTU];
};
static struct arp_entry arp_table[ARP_ENTRIES];

static struct {
    uint16_t port;
    udp_handler handler;
} udp_listeners[UDP_LISTENERS];

/* Un ping a la vez. */
static volatile bool ping_busy;
static struct {
    uint16_t id, seq;
    ip4_t dst;
    volatile bool got;
    uint64_t sent_tick, got_tick;
    uint8_t ttl;
} ping;

static uint64_t icmp_window_tick;
static uint32_t icmp_window_count;

static const uint8_t broadcast_mac[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

/* ---------- Utilidades ---------- */

static uint32_t csum_add(uint32_t sum, const uint8_t *p, size_t len) {
    while (len > 1) {
        sum += (uint32_t)((p[0] << 8) | p[1]);
        p += 2;
        len -= 2;
    }
    if (len) {
        sum += (uint32_t)(p[0] << 8);
    }
    return sum;
}

static uint16_t csum_finish(uint32_t sum) {
    while (sum >> 16) {
        sum = (sum & 0xffff) + (sum >> 16);
    }
    return (uint16_t)~sum;
}

static int mask_bits(ip4_t mask) {
    int n = 0;
    while (n < 32 && (mask & (0x80000000u >> n))) n++;
    return n;
}

void net_format_ip(ip4_t ip, char *out) {
    int pos = 0;
    for (int i = 3; i >= 0; i--) {
        unsigned v = (ip >> (i * 8)) & 0xff;
        if (v >= 100) out[pos++] = (char)('0' + v / 100);
        if (v >= 10) out[pos++] = (char)('0' + (v / 10) % 10);
        out[pos++] = (char)('0' + v % 10);
        if (i) out[pos++] = '.';
    }
    out[pos] = '\0';
}

bool net_parse_ip(const char *s, ip4_t *out) {
    ip4_t ip = 0;
    for (int part = 0; part < 4; part++) {
        if (*s < '0' || *s > '9') return false;
        unsigned v = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10 + (unsigned)(*s++ - '0');
            if (++digits > 3 || v > 255) return false;
        }
        ip = (ip << 8) | v;
        if (part < 3) {
            if (*s != '.') return false;
            s++;
        }
    }
    if (*s != '\0') return false;
    *out = ip;
    return true;
}

static bool ip_is_broadcast(struct netif *nif, ip4_t ip) {
    return ip == 0xffffffffu || (nif->mask != 0 && nif->mask != 0xffffffffu && ip == (nif->ip | ~nif->mask));
}

/* Direcciones que nunca pueden ser el origen de un paquete legítimo. */
static bool ip_bad_source(struct netif *nif, ip4_t ip) {
    uint8_t first = (uint8_t)(ip >> 24);
    return first >= 224                   /* Multidifusión y reservadas. */
        || first == 127                   /* Bucle local: no llega por cable. */
        || (ip != 0 && ip_is_broadcast(nif, ip))
        || (ip == nif->ip && ip != 0);    /* Alguien se hace pasar por nosotros. */
}

void netdrv_random_mac(uint8_t mac[6]) {
    random_bytes(mac, 6);
    mac[0] = (uint8_t)((mac[0] & 0xfc) | 0x02);
}

int net_if_count(void) {
    return if_count;
}

struct netif *net_if_get(int i) {
    return i >= 0 && i < if_count ? ifs[i] : NULL;
}

struct netif *net_register(const struct netif_ops *ops, void *driver, const char *model, const uint8_t mac[6]) {
    if (if_count >= NET_MAX_IFS) {
        return NULL;
    }
    static struct netif storage[NET_MAX_IFS];
    struct netif *nif = &storage[if_count];
    memset(nif, 0, sizeof(*nif));
    nif->name[0] = 'r';
    nif->name[1] = 'e';
    nif->name[2] = 'd';
    nif->name[3] = (char)('0' + if_count);
    nif->ops = ops;
    nif->driver = driver;
    nif->model = model;
    memcpy(nif->mac, mac, 6);
    ifs[if_count++] = nif;
    return nif;
}

/* ---------- Envío ---------- */

static bool eth_send_locked(struct netif *nif, const uint8_t dst_mac[6], uint16_t type,
                            const uint8_t *payload, size_t len) {
    if (len > NET_MTU) {
        return false;
    }
    uint8_t *f = nif->txbuf;
    memcpy(f, dst_mac, 6);
    memcpy(f + 6, nif->mac, 6);
    net_put16(f + 12, type);
    memcpy(f + ETH_HDR, payload, len);
    size_t total = ETH_HDR + len;
    if (total < 60) { /* Trama mínima de Ethernet, rellena con ceros. */
        memset(f + total, 0, 60 - total);
        total = 60;
    }
    if (!nif->ops->send(nif, f, total)) {
        return false;
    }
    nif->tx_packets++;
    nif->tx_bytes += total;
    return true;
}

static void arp_send_locked(struct netif *nif, uint16_t op, const uint8_t target_mac[6], ip4_t target_ip,
                            const uint8_t *dst_mac) {
    uint8_t p[28];
    net_put16(p, 1);          /* Ethernet. */
    net_put16(p + 2, ETH_IPV4);
    p[4] = 6;
    p[5] = 4;
    net_put16(p + 6, op);
    memcpy(p + 8, nif->mac, 6);
    net_put32(p + 14, nif->ip);
    memcpy(p + 18, target_mac, 6);
    net_put32(p + 24, target_ip);
    eth_send_locked(nif, dst_mac, ETH_ARP, p, sizeof(p));
}

static struct arp_entry *arp_find(struct netif *nif, ip4_t ip) {
    for (int i = 0; i < ARP_ENTRIES; i++) {
        if (arp_table[i].state != ARP_FREE && arp_table[i].nif == nif && arp_table[i].ip == ip) {
            return &arp_table[i];
        }
    }
    return NULL;
}

/* Lugar para una entrada nueva: una libre o, si no, la más vieja. */
static struct arp_entry *arp_slot(void) {
    struct arp_entry *oldest = &arp_table[0];
    for (int i = 0; i < ARP_ENTRIES; i++) {
        if (arp_table[i].state == ARP_FREE) {
            return &arp_table[i];
        }
        if (arp_table[i].time < oldest->time) {
            oldest = &arp_table[i];
        }
    }
    return oldest;
}

/* Manda un paquete IP ya armado (cabecera incluida) al siguiente salto. */
static bool ip_output_locked(struct netif *nif, ip4_t dst, const uint8_t *packet, size_t len) {
    if (ip_is_broadcast(nif, dst) || nif->ip == 0) {
        return eth_send_locked(nif, broadcast_mac, ETH_IPV4, packet, len);
    }
    ip4_t hop = dst;
    if ((dst & nif->mask) != (nif->ip & nif->mask)) {
        if (nif->gateway == 0) {
            return false;   /* Fuera de la red local y sin puerta de enlace. */
        }
        hop = nif->gateway;
    }
    struct arp_entry *e = arp_find(nif, hop);
    if (e != NULL && e->state == ARP_OK) {
        return eth_send_locked(nif, e->mac, ETH_IPV4, packet, len);
    }
    if (e == NULL) {
        e = arp_slot();
        e->state = ARP_PENDING;
        e->nif = nif;
        e->ip = hop;
        e->time = timer_ticks();
        arp_send_locked(nif, 1, (const uint8_t[6]){ 0 }, hop, broadcast_mac);
    }
    /* Guarda el último paquete hasta que llegue la respuesta. */
    memcpy(e->pending, packet, len);
    e->pending_len = (uint16_t)len;
    return true;
}

/* Arma la cabecera IPv4 delante de hdr+data y la manda. */
bool net_ip_send_locked(struct netif *nif, ip4_t src, ip4_t dst, uint8_t proto,
                           const uint8_t *hdr, size_t hlen, const uint8_t *data, size_t dlen) {
    static uint8_t packet[NET_MTU];
    if (IP_HDR + hlen + dlen > NET_MTU) {
        return false;
    }
    uint8_t *ip = packet;
    ip[0] = 0x45;
    ip[1] = 0;
    net_put16(ip + 2, (uint16_t)(IP_HDR + hlen + dlen));
    net_put16(ip + 4, ip_ident++);
    net_put16(ip + 6, 0x4000);    /* No fragmentar. */
    ip[8] = 64;
    ip[9] = proto;
    net_put16(ip + 10, 0);
    net_put32(ip + 12, src);
    net_put32(ip + 16, dst);
    net_put16(ip + 10, csum_finish(csum_add(0, ip, IP_HDR)));
    memcpy(ip + IP_HDR, hdr, hlen);
    if (dlen) memcpy(ip + IP_HDR + hlen, data, dlen);
    return ip_output_locked(nif, dst, packet, IP_HDR + hlen + dlen);
}

bool net_udp_send_locked(struct netif *nif, ip4_t dst, uint16_t src_port, uint16_t dst_port,
                         const void *data, size_t len) {
    if (len > NET_MTU - IP_HDR - UDP_HDR) {
        return false;
    }
    uint8_t h[UDP_HDR];
    net_put16(h, src_port);
    net_put16(h + 2, dst_port);
    net_put16(h + 4, (uint16_t)(UDP_HDR + len));
    net_put16(h + 6, 0);
    /* Suma de control con la pseudo cabecera (origen, destino, protocolo, largo). */
    uint8_t pseudo[12];
    net_put32(pseudo, nif->ip);
    net_put32(pseudo + 4, dst);
    pseudo[8] = 0;
    pseudo[9] = IP_UDP;
    net_put16(pseudo + 10, (uint16_t)(UDP_HDR + len));
    uint32_t sum = csum_add(csum_add(csum_add(0, pseudo, 12), h, UDP_HDR), data, len);
    uint16_t c = csum_finish(sum);
    net_put16(h + 6, c == 0 ? 0xffff : c);
    return net_ip_send_locked(nif, nif->ip, dst, IP_UDP, h, UDP_HDR, data, len);
}

void net_udp_unlisten_locked(uint16_t port) {
    for (int i = 0; i < UDP_LISTENERS; i++) {
        if (udp_listeners[i].handler != NULL && udp_listeners[i].port == port) {
            udp_listeners[i].handler = NULL;
        }
    }
}

bool net_udp_listen_locked(uint16_t port, udp_handler handler) {
    for (int i = 0; i < UDP_LISTENERS; i++) {
        if (udp_listeners[i].handler != NULL && udp_listeners[i].port == port) {
            return false;
        }
    }
    for (int i = 0; i < UDP_LISTENERS; i++) {
        if (udp_listeners[i].handler == NULL) {
            udp_listeners[i].port = port;
            udp_listeners[i].handler = handler;
            return true;
        }
    }
    return false;
}

uint64_t net_lock_take(void) {
    return spin_lock(&net_lock);
}

void net_lock_release(uint64_t flags) {
    spin_unlock(&net_lock, flags);
}

bool net_udp_listen(uint16_t port, udp_handler handler) {
    uint64_t f = spin_lock(&net_lock);
    bool ok = net_udp_listen_locked(port, handler);
    spin_unlock(&net_lock, f);
    return ok;
}

/* ---------- Recepción ---------- */

static void arp_input(struct netif *nif, const uint8_t *p, size_t len) {
    if (len < 28 || net_get16(p) != 1 || net_get16(p + 2) != ETH_IPV4 || p[4] != 6 || p[5] != 4) {
        nif->rx_dropped++;
        return;
    }
    uint16_t op = net_get16(p + 6);
    const uint8_t *sender_mac = p + 8;
    ip4_t sender_ip = net_get32(p + 14);
    ip4_t target_ip = net_get32(p + 24);
    if (sender_mac[0] & 1 || sender_ip == 0 || ip_bad_source(nif, sender_ip)) {
        nif->rx_dropped++;
        return;   /* Una MAC de grupo o una IP imposible: mentira segura. */
    }
    struct arp_entry *e = arp_find(nif, sender_ip);
    bool for_us = nif->ip != 0 && target_ip == nif->ip;
    if (e != NULL && e->state == ARP_PENDING) {
        /* La respuesta que esperábamos (o una pregunta del mismo equipo). */
        memcpy(e->mac, sender_mac, 6);
        e->state = ARP_OK;
        e->time = timer_ticks();
        if (e->pending_len) {
            eth_send_locked(nif, e->mac, ETH_IPV4, e->pending, e->pending_len);
            e->pending_len = 0;
        }
    } else if (e == NULL && for_us && op == 1) {
        /* Alguien nos pregunta: lo anotamos para poder contestarle. Una
         * entrada que ya existe NO se cambia así (evita el envenenamiento
         * de ARP); se renueva preguntando cuando caduca. */
        e = arp_slot();
        e->state = ARP_OK;
        e->nif = nif;
        e->ip = sender_ip;
        memcpy(e->mac, sender_mac, 6);
        e->time = timer_ticks();
        e->pending_len = 0;
    }
    if (op == 1 && for_us) {
        arp_send_locked(nif, 2, sender_mac, sender_ip, sender_mac);
    }
}

static void icmp_input(struct netif *nif, ip4_t src, uint8_t ttl, const uint8_t *p, size_t len) {
    if (len < 8 || csum_finish(csum_add(0, p, len)) != 0) {
        nif->rx_dropped++;
        return;
    }
    if (p[0] == 8 && p[1] == 0) {
        /* Eco: contestar con los mismos datos, con un límite por segundo
         * para que nadie nos use para inundar la red. */
        uint64_t now = timer_ticks();
        if (now - icmp_window_tick >= TIMER_HZ) {
            icmp_window_tick = now;
            icmp_window_count = 0;
        }
        if (++icmp_window_count > ICMP_REPLIES_PER_S) {
            return;
        }
        static uint8_t reply[NET_MTU];
        memcpy(reply, p, len);
        reply[0] = 0;
        net_put16(reply + 2, 0);
        net_put16(reply + 2, csum_finish(csum_add(0, reply, len)));
        net_ip_send_locked(nif, nif->ip, src, IP_ICMP, reply, len, NULL, 0);
    } else if (p[0] == 0 && p[1] == 0) {
        if (ping_busy && !ping.got && src == ping.dst
         && net_get16(p + 4) == ping.id && net_get16(p + 6) == ping.seq) {
            ping.ttl = ttl;
            ping.got_tick = timer_ticks();
            ping.got = true;
        }
    }
}

static void udp_input(struct netif *nif, ip4_t src, ip4_t dst, const uint8_t *p, size_t len) {
    if (len < UDP_HDR) {
        nif->rx_dropped++;
        return;
    }
    uint16_t ulen = net_get16(p + 4);
    if (ulen < UDP_HDR || ulen > len) {
        nif->rx_dropped++;
        return;
    }
    if (net_get16(p + 6) != 0) {
        uint8_t pseudo[12];
        net_put32(pseudo, src);
        net_put32(pseudo + 4, dst);
        pseudo[8] = 0;
        pseudo[9] = IP_UDP;
        net_put16(pseudo + 10, ulen);
        if (csum_finish(csum_add(csum_add(0, pseudo, 12), p, ulen)) != 0) {
            nif->rx_dropped++;
            return;
        }
    }
    uint16_t port = net_get16(p + 2);
    for (int i = 0; i < UDP_LISTENERS; i++) {
        if (udp_listeners[i].handler != NULL && udp_listeners[i].port == port) {
            udp_listeners[i].handler(nif, src, net_get16(p), dst, port, p + UDP_HDR, ulen - UDP_HDR);
            return;
        }
    }
    /* Puerto cerrado: se descarta en silencio (sin avisar a quien escanea). */
}

static void ipv4_input(struct netif *nif, const uint8_t *p, size_t len) {
    if (len < IP_HDR || (p[0] >> 4) != 4) {
        nif->rx_dropped++;
        return;
    }
    size_t ihl = (size_t)(p[0] & 0x0f) * 4;
    uint16_t total = net_get16(p + 2);
    if (ihl < IP_HDR || ihl > len || total < ihl || total > len
     || csum_finish(csum_add(0, p, ihl)) != 0) {
        nif->rx_dropped++;
        return;
    }
    /* Fragmentos: no se rearman (fuente clásica de ataques); se descartan. */
    if ((net_get16(p + 6) & 0x3fff) != 0) {
        nif->rx_dropped++;
        return;
    }
    ip4_t src = net_get32(p + 12);
    ip4_t dst = net_get32(p + 16);
    uint8_t proto = p[9];
    bool broadcast = ip_is_broadcast(nif, dst);
    bool unconfigured_udp = nif->ip == 0 && proto == IP_UDP;
    bool for_us = dst == nif->ip && nif->ip != 0;
    /* Origen 0.0.0.0 solo vale para DHCP (UDP). */
    if (ip_bad_source(nif, src) || (src == 0 && proto != IP_UDP)
     || (!for_us && !broadcast && !unconfigured_udp)) {
        nif->rx_dropped++;
        return;
    }
    const uint8_t *payload = p + ihl;
    size_t plen = total - ihl;
    if (proto == IP_ICMP && !broadcast && nif->ip != 0) {
        icmp_input(nif, src, p[8], payload, plen);
    } else if (proto == IP_UDP) {
        udp_input(nif, src, dst, payload, plen);
    } else if (proto == IP_TCP && for_us) {
        tcp_input_locked(nif, src, payload, plen);
    } else {
        nif->rx_dropped++;
    }
}

static void eth_input(struct netif *nif, const uint8_t *f, size_t len) {
    if (len < ETH_HDR) {
        nif->rx_dropped++;
        return;
    }
    nif->rx_packets++;
    nif->rx_bytes += len;
    if (memcmp(f, nif->mac, 6) != 0 && memcmp(f, broadcast_mac, 6) != 0) {
        nif->rx_dropped++;
        return;
    }
    uint16_t type = net_get16(f + 12);
    if (type == ETH_ARP) {
        arp_input(nif, f + ETH_HDR, len - ETH_HDR);
    } else if (type == ETH_IPV4) {
        ipv4_input(nif, f + ETH_HDR, len - ETH_HDR);
    } else {
        nif->rx_dropped++;  /* IPv6 y otros: todavía no. */
    }
}

/* ---------- Configuración ---------- */

void net_configure_locked(struct netif *nif, ip4_t ip, ip4_t mask, ip4_t gw, ip4_t dns1, ip4_t dns2) {
    bool changed = nif->ip != ip || nif->mask != mask || nif->gateway != gw;
    nif->ip = ip;
    nif->mask = mask;
    nif->gateway = gw;
    nif->dns[0] = dns1;
    nif->dns[1] = dns2;
    if (changed) {
        /* Las direcciones aprendidas pueden ya no valer. */
        for (int i = 0; i < ARP_ENTRIES; i++) {
            if (arp_table[i].nif == nif) arp_table[i].state = ARP_FREE;
        }
    }
    if (ip != 0 && changed) {
        char a[16], g[16], d[16];
        net_format_ip(ip, a);
        net_format_ip(gw, g);
        net_format_ip(dns1, d);
        kprintf("Red: %s conectada: IP %s/%d, puerta de enlace %s, DNS %s\n",
                nif->name, a, mask_bits(mask), g, d);
    }
}

/* ---------- Hilo de la red ---------- */

static void arp_tick_locked(uint64_t now) {
    for (int i = 0; i < ARP_ENTRIES; i++) {
        struct arp_entry *e = &arp_table[i];
        if (e->state == ARP_PENDING && now - e->time > ARP_WAIT_S * TIMER_HZ) {
            e->state = ARP_FREE;
            e->pending_len = 0;
        } else if (e->state == ARP_OK && now - e->time > ARP_TTL_S * TIMER_HZ) {
            e->state = ARP_FREE;
        }
    }
}

static void net_thread(void *arg) {
    (void)arg;
    static uint8_t frame[NET_FRAME_MAX];
    uint64_t last_slow = 0;
    for (;;) {
        bool busy = false;
        for (int i = 0; i < if_count; i++) {
            struct netif *nif = ifs[i];
            uint64_t f = spin_lock(&net_lock);
            /* Hasta 32 tramas por vuelta, para no acaparar el procesador. */
            for (int n = 0; n < 32; n++) {
                size_t len = nif->ops->poll(nif, frame);
                if (len == 0) break;
                busy = true;
                eth_input(nif, frame, len);
            }
            spin_unlock(&net_lock, f);
        }
        uint64_t now = timer_ticks();
        if (now - last_slow >= TIMER_HZ / 4) {
            last_slow = now;
            for (int i = 0; i < if_count; i++) {
                struct netif *nif = ifs[i];
                uint64_t f = spin_lock(&net_lock);
                bool link = nif->ops->link_up(nif);
                if (link && !nif->link) {
                    nif->link = true;
                    kprintf("Red: %s, cable conectado. Pidiendo direccion (DHCP)...\n", nif->name);
                    dhcp_start_locked(nif);
                } else if (!link && nif->link) {
                    nif->link = false;
                    nif->dhcp = DHCP_OFF;
                    net_configure_locked(nif, 0, 0, 0, 0, 0);
                    kprintf("Red: %s, cable desconectado\n", nif->name);
                }
                if (nif->link) {
                    dhcp_tick_locked(nif, now);
                }
                arp_tick_locked(now);
                spin_unlock(&net_lock, f);
            }
        }
        {
            uint64_t f = spin_lock(&net_lock);
            tcp_tick_locked(now);
            spin_unlock(&net_lock, f);
        }
        if (!busy) {
            thread_sleep_ms(1000 / TIMER_HZ);
        }
    }
}

void net_init(void) {
    random_bytes(&ip_ident, sizeof(ip_ident));
    dhcp_init();
    e1000_init();
    virtio_net_init();
    rtl8139_init();
    rtl8168_init();
    if (if_count == 0) {
        kprintf("Red: no se encontro ninguna tarjeta de red compatible\n");
        return;
    }
    for (int i = 0; i < if_count; i++) {
        const uint8_t *m = ifs[i]->mac;
        kprintf("Red: %s, %s, MAC %02x:%02x:%02x:%02x:%02x:%02x\n", ifs[i]->name, ifs[i]->model,
                m[0], m[1], m[2], m[3], m[4], m[5]);
    }
    thread_create("red", net_thread, NULL, NULL);
}

/* ---------- Ping ---------- */

struct netif *net_route_locked(ip4_t dst) {
    for (int i = 0; i < if_count; i++) {
        if (ifs[i]->ip != 0 && (dst & ifs[i]->mask) == (ifs[i]->ip & ifs[i]->mask)) return ifs[i];
    }
    for (int i = 0; i < if_count; i++) {
        if (ifs[i]->ip != 0 && ifs[i]->gateway != 0) return ifs[i];
    }
    return NULL;
}

int net_ping(ip4_t dst, uint16_t seq, uint32_t timeout_ms, uint8_t *ttl_out) {
    while (__atomic_exchange_n(&ping_busy, true, __ATOMIC_ACQUIRE)) {
        thread_sleep_ms(10);
    }
    uint64_t f = spin_lock(&net_lock);
    struct netif *nif = net_route_locked(dst);
    if (nif == NULL) {
        spin_unlock(&net_lock, f);
        __atomic_store_n(&ping_busy, false, __ATOMIC_RELEASE);
        return -2;
    }
    uint16_t id;
    random_bytes(&id, sizeof(id));
    ping.id = id;
    ping.seq = seq;
    ping.dst = dst;
    ping.got = false;
    uint8_t msg[8 + 32];
    msg[0] = 8;
    msg[1] = 0;
    net_put16(msg + 2, 0);
    net_put16(msg + 4, id);
    net_put16(msg + 6, seq);
    for (int i = 0; i < 32; i++) msg[8 + i] = (uint8_t)("MONE: hola desde el camaron! ;-)"[i]);
    net_put16(msg + 2, csum_finish(csum_add(0, msg, sizeof(msg))));
    ping.sent_tick = timer_ticks();
    bool sent = net_ip_send_locked(nif, nif->ip, dst, IP_ICMP, msg, sizeof(msg), NULL, 0);
    spin_unlock(&net_lock, f);

    int result = -1;
    uint64_t deadline = ping.sent_tick + (timeout_ms * TIMER_HZ + 999) / 1000;
    while (sent && timer_ticks() < deadline) {
        if (ping.got) {
            result = (int)((ping.got_tick - ping.sent_tick) * 1000 / TIMER_HZ);
            if (ttl_out) *ttl_out = ping.ttl;
            break;
        }
        thread_sleep_ms(10);
    }
    __atomic_store_n(&ping_busy, false, __ATOMIC_RELEASE);
    return result;
}

/* ---------- Comandos ---------- */

void net_cmd_info(void) {
    if (if_count == 0) {
        kprintf("  No hay ninguna tarjeta de red compatible (por ahora: Intel e1000/e1000e, virtio-net y Realtek RTL8139).\n");
        return;
    }
    for (int i = 0; i < if_count; i++) {
        struct netif *n = ifs[i];
        const uint8_t *m = n->mac;
        kprintf("  %s: %s\n", n->name, n->model);
        kprintf("    MAC %02x:%02x:%02x:%02x:%02x:%02x, cable %s\n", m[0], m[1], m[2], m[3], m[4], m[5],
                n->link ? "conectado" : "desconectado");
        if (n->ip != 0) {
            char a[16], g[16], d1[16], d2[16];
            net_format_ip(n->ip, a);
            net_format_ip(n->gateway, g);
            net_format_ip(n->dns[0], d1);
            net_format_ip(n->dns[1], d2);
            kprintf("    IP %s/%d, puerta de enlace %s\n", a, mask_bits(n->mask), g);
            kprintf("    DNS %s%s%s\n", d1, n->dns[1] ? ", " : "", n->dns[1] ? d2 : "");
            if (n->lease_secs != 0) {
                uint64_t used = (timer_ticks() - n->lease_start) / TIMER_HZ;
                uint64_t left = used < n->lease_secs ? n->lease_secs - used : 0;
                kprintf("    Direccion prestada por DHCP: quedan %lu h %lu min\n", left / 3600, (left / 60) % 60);
            }
        } else {
            kprintf("    Sin direccion IP todavia%s\n", n->dhcp != DHCP_OFF ? " (pidiendola por DHCP)" : "");
        }
        kprintf("    Paquetes: %lu recibidos (%lu descartados), %lu enviados\n",
                n->rx_packets, n->rx_dropped, n->tx_packets);
    }
}

void net_cmd_ping(const char *args) {
    while (*args == ' ') args++;
    ip4_t dst;
    if (*args == '\0') {
        kprintf("Uso: ping <direccion o nombre>, por ejemplo: ping 10.0.2.2\n");
        return;
    }
    int err = net_resolve(args, &dst);
    if (err != 0) {
        kprintf("No se encontro '%s': %s\n", args, net_resolve_error(err));
        return;
    }
    char a[16];
    net_format_ip(dst, a);
    if (net_parse_ip(args, &dst)) {
        kprintf("Haciendo ping a %s con 32 bytes:\n", a);
    } else {
        kprintf("Haciendo ping a %s [%s] con 32 bytes:\n", args, a);
    }
    int received = 0;
    for (uint16_t seq = 1; seq <= 4; seq++) {
        uint8_t ttl = 0;
        int ms = net_ping(dst, seq, 1000, &ttl);
        if (ms == -2) {
            kprintf("  No hay red: falta una direccion IP (mira 'red').\n");
            return;
        }
        if (ms >= 0) {
            received++;
            if (ms < 10) {
                kprintf("  Respuesta de %s: tiempo<10 ms TTL=%u\n", a, ttl);
            } else {
                kprintf("  Respuesta de %s: tiempo=%d ms TTL=%u\n", a, ms, ttl);
            }
        } else {
            kprintf("  Sin respuesta (tiempo agotado).\n");
        }
        if (seq < 4) thread_sleep_ms(ms >= 0 ? 1000 - (uint64_t)(ms < 1000 ? ms : 0) : 0);
    }
    kprintf("  Ping a %s: 4 enviados, %d recibidos, %d perdidos\n", a, received, 4 - received);
}
