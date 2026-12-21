/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Cliente DHCP (RFC 2131): pide prestada una dirección IP al enrutador de
 * casa y aprende la máscara, la puerta de enlace y los servidores DNS.
 *
 *   DISCOVER (¿quién me da una dirección?) -> OFFER (te ofrezco esta)
 *   REQUEST  (quiero esa)                  -> ACK   (es tuya por N segundos)
 *
 * A mitad del préstamo se pide renovarlo. Las respuestas se revisan con
 * cuidado: el número de transacción (al azar) y la MAC deben coincidir, y
 * las opciones se leen sin salirse del paquete. */
#include "net.h"
#include "console.h"
#include "random.h"
#include "timer.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);

#define PORT_SERVER 67
#define PORT_CLIENT 68
#define MAGIC 0x63825363u
#define FIXED 240              /* Parte fija + "galleta mágica". */

#define MSG_DISCOVER 1
#define MSG_OFFER    2
#define MSG_REQUEST  3
#define MSG_ACK      5
#define MSG_NAK      6

#define OPT_PAD       0
#define OPT_MASK      1
#define OPT_ROUTER    3
#define OPT_DNS       6
#define OPT_HOSTNAME  12
#define OPT_REQ_IP    50
#define OPT_LEASE     51
#define OPT_MSG_TYPE  53
#define OPT_SERVER_ID 54
#define OPT_PARAMS    55
#define OPT_CLIENT_ID 61
#define OPT_END       255

static void send_message(struct netif *nif, uint8_t type) {
    static uint8_t p[FIXED + 64];
    memset(p, 0, sizeof(p));
    p[0] = 1;              /* Pregunta. */
    p[1] = 1;              /* Ethernet. */
    p[2] = 6;
    net_put32(p + 4, nif->dhcp_xid);
    bool renewing = nif->dhcp == DHCP_RENEWING;
    if (!renewing) {
        net_put16(p + 10, 0x8000);   /* Contestar por difusión: aún no tenemos IP. */
    } else {
        net_put32(p + 12, nif->ip);  /* ciaddr */
    }
    memcpy(p + 28, nif->mac, 6);
    net_put32(p + 236, MAGIC);
    size_t o = FIXED;
    p[o++] = OPT_MSG_TYPE; p[o++] = 1; p[o++] = type;
    p[o++] = OPT_CLIENT_ID; p[o++] = 7; p[o++] = 1;
    memcpy(p + o, nif->mac, 6); o += 6;
    p[o++] = OPT_HOSTNAME; p[o++] = 4;
    memcpy(p + o, "mone", 4); o += 4;
    if (type == MSG_REQUEST && !renewing) {
        p[o++] = OPT_REQ_IP; p[o++] = 4; net_put32(p + o, nif->dhcp_offer); o += 4;
        p[o++] = OPT_SERVER_ID; p[o++] = 4; net_put32(p + o, nif->dhcp_server); o += 4;
    }
    p[o++] = OPT_PARAMS; p[o++] = 4;
    p[o++] = OPT_MASK; p[o++] = OPT_ROUTER; p[o++] = OPT_DNS; p[o++] = OPT_LEASE;
    p[o++] = OPT_END;
    ip4_t dst = renewing && nif->dhcp_server ? nif->dhcp_server : 0xffffffffu;
    net_udp_send_locked(nif, dst, PORT_CLIENT, PORT_SERVER, p, o);
}

/* Reintentos: 2, 4, 8, 16 y luego cada 32 s, con un poco de azar para que
 * muchas PC que arrancan juntas no pregunten al mismo tiempo. */
static uint64_t retry_delay(struct netif *nif) {
    uint32_t s = nif->dhcp_tries < 5 ? 2u << nif->dhcp_tries : 32;
    uint8_t jitter;
    random_bytes(&jitter, 1);
    return (uint64_t)s * TIMER_HZ + (jitter % TIMER_HZ);
}

static void discover(struct netif *nif, uint64_t now) {
    random_bytes(&nif->dhcp_xid, sizeof(nif->dhcp_xid));
    nif->dhcp = DHCP_SELECTING;
    nif->dhcp_offer = 0;
    nif->dhcp_server = 0;
    send_message(nif, MSG_DISCOVER);
    nif->dhcp_next = now + retry_delay(nif);
    nif->dhcp_tries++;
}

void dhcp_start_locked(struct netif *nif) {
    nif->dhcp_tries = 0;
    nif->lease_secs = 0;
    discover(nif, timer_ticks());
}

void dhcp_tick_locked(struct netif *nif, uint64_t now) {
    if (nif->dhcp == DHCP_OFF || now < nif->dhcp_next) {
        return;
    }
    switch (nif->dhcp) {
    case DHCP_SELECTING:
        discover(nif, now);
        break;
    case DHCP_REQUESTING:
        if (nif->dhcp_tries >= 4) {
            nif->dhcp_tries = 0;
            discover(nif, now);
        } else {
            send_message(nif, MSG_REQUEST);
            nif->dhcp_next = now + retry_delay(nif);
            nif->dhcp_tries++;
        }
        break;
    case DHCP_BOUND:
    case DHCP_RENEWING: {
        uint64_t used = (now - nif->lease_start) / TIMER_HZ;
        if (used >= nif->lease_secs) {
            kprintf("Red: %s, se acabo el prestamo de la direccion; pidiendo otra\n", nif->name);
            net_configure_locked(nif, 0, 0, 0, 0, 0);
            nif->dhcp_tries = 0;
            nif->lease_secs = 0;
            discover(nif, now);
            break;
        }
        if (nif->dhcp == DHCP_BOUND) {
            random_bytes(&nif->dhcp_xid, sizeof(nif->dhcp_xid));
            nif->dhcp = DHCP_RENEWING;
        }
        /* Pasado el 87,5 % del préstamo se pregunta a cualquier servidor. */
        if (used * 8 >= nif->lease_secs * 7) {
            nif->dhcp_server = 0;
        }
        send_message(nif, MSG_REQUEST);
        uint64_t left = nif->lease_secs - used;
        uint64_t wait = left / 2 < 60 ? (left / 2 < 5 ? 5 : left / 2) : 60;
        nif->dhcp_next = now + wait * TIMER_HZ;
        break;
    }
    default:
        break;
    }
}

static bool valid_host_ip(ip4_t ip) {
    uint8_t first = (uint8_t)(ip >> 24);
    return ip != 0 && first != 0 && first != 127 && first < 224;
}

static bool valid_mask(ip4_t mask) {
    /* Unos seguidos y luego ceros, entre /8 y /30. */
    ip4_t inv = ~mask;
    return (inv & (inv + 1)) == 0 && mask >= 0xff000000u && mask <= 0xfffffffcu;
}

struct offer {
    uint8_t type;
    ip4_t mask, router, dns[2], server;
    uint32_t lease;
};

static bool parse_options(const uint8_t *p, size_t len, struct offer *o) {
    memset(o, 0, sizeof(*o));
    size_t i = FIXED;
    while (i < len) {
        uint8_t code = p[i++];
        if (code == OPT_PAD) continue;
        if (code == OPT_END) break;
        if (i >= len) return false;
        uint8_t olen = p[i++];
        if (olen > len - i) return false;   /* La opción se sale del paquete. */
        const uint8_t *v = p + i;
        switch (code) {
        case OPT_MSG_TYPE:  if (olen == 1) o->type = v[0]; break;
        case OPT_MASK:      if (olen == 4) o->mask = net_get32(v); break;
        case OPT_ROUTER:    if (olen >= 4) o->router = net_get32(v); break;
        case OPT_DNS:
            if (olen >= 4) o->dns[0] = net_get32(v);
            if (olen >= 8) o->dns[1] = net_get32(v + 4);
            break;
        case OPT_LEASE:     if (olen == 4) o->lease = net_get32(v); break;
        case OPT_SERVER_ID: if (olen == 4) o->server = net_get32(v); break;
        default: break;
        }
        i += olen;
    }
    return o->type != 0;
}

static void on_reply(struct netif *nif, ip4_t src, uint16_t src_port, ip4_t dst, uint16_t dst_port,
                     const uint8_t *p, size_t len) {
    (void)dst_port;
    (void)src;
    (void)dst;
    if (src_port != PORT_SERVER || len < FIXED || p[0] != 2 || p[1] != 1 || p[2] != 6
     || nif->dhcp == DHCP_OFF || nif->dhcp == DHCP_BOUND
     || net_get32(p + 4) != nif->dhcp_xid || memcmp(p + 28, nif->mac, 6) != 0
     || net_get32(p + 236) != MAGIC) {
        return;
    }
    struct offer o;
    if (!parse_options(p, len, &o)) {
        return;
    }
    ip4_t yiaddr = net_get32(p + 16);
    uint64_t now = timer_ticks();

    if (o.type == MSG_OFFER && nif->dhcp == DHCP_SELECTING) {
        if (!valid_host_ip(yiaddr) || !valid_host_ip(o.server)) {
            return;
        }
        nif->dhcp_offer = yiaddr;
        nif->dhcp_server = o.server;
        nif->dhcp = DHCP_REQUESTING;
        nif->dhcp_tries = 0;
        send_message(nif, MSG_REQUEST);
        nif->dhcp_next = now + retry_delay(nif);
        nif->dhcp_tries++;
    } else if (o.type == MSG_ACK && (nif->dhcp == DHCP_REQUESTING || nif->dhcp == DHCP_RENEWING)) {
        ip4_t expected = nif->dhcp == DHCP_REQUESTING ? nif->dhcp_offer : nif->ip;
        if (yiaddr != expected || !valid_host_ip(yiaddr)
         || (nif->dhcp_server != 0 && o.server != 0 && o.server != nif->dhcp_server)) {
            return;
        }
        if (o.server != 0) {
            nif->dhcp_server = o.server;
        }
        ip4_t mask = valid_mask(o.mask) ? o.mask : 0xffffff00u;
        /* La puerta de enlace tiene que estar en nuestra red local. */
        ip4_t gw = valid_host_ip(o.router) && (o.router & mask) == (yiaddr & mask) && o.router != yiaddr
                 ? o.router : 0;
        ip4_t dns1 = valid_host_ip(o.dns[0]) ? o.dns[0] : 0;
        ip4_t dns2 = valid_host_ip(o.dns[1]) ? o.dns[1] : 0;
        uint32_t lease = o.lease == 0 ? 3600 : o.lease;
        if (lease < 60) lease = 60;
        if (lease > 365u * 24 * 3600) lease = 365u * 24 * 3600;   /* También "para siempre" (0xffffffff). */
        nif->lease_start = now;
        nif->lease_secs = lease;
        nif->dhcp = DHCP_BOUND;
        nif->dhcp_tries = 0;
        nif->dhcp_next = now + (uint64_t)(lease / 2) * TIMER_HZ;
        net_configure_locked(nif, yiaddr, mask, gw, dns1, dns2);
    } else if (o.type == MSG_NAK && (nif->dhcp == DHCP_REQUESTING || nif->dhcp == DHCP_RENEWING)) {
        if (nif->dhcp_server != 0 && o.server != 0 && o.server != nif->dhcp_server) {
            return;
        }
        kprintf("Red: %s, el servidor DHCP rechazo la direccion; pidiendo otra\n", nif->name);
        net_configure_locked(nif, 0, 0, 0, 0, 0);
        nif->dhcp_tries = 0;
        nif->lease_secs = 0;
        discover(nif, now);
    }
}

void dhcp_init(void) {
    net_udp_listen(PORT_CLIENT, on_reply);
}
