/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Cliente DNS: convierte nombres ("ejemplo.com") en direcciones IPv4
 * preguntando a los servidores DNS que dio el DHCP.
 *
 * Seguridad (contra respuestas falsas, el "envenenamiento de DNS"):
 *   - cada pregunta sale de un puerto al azar y con un número al azar; la
 *     respuesta debe venir del servidor preguntado, al puerto 53, con ese
 *     número y con la misma pregunta;
 *   - los nombres se leen sin salirse del paquete y con un límite de saltos
 *     (los "punteros" de DNS pueden formar bucles);
 *   - solo se aceptan direcciones del nombre preguntado o de sus alias
 *     (CNAME) dentro de la misma respuesta;
 *   - la caché guarda pocas respuestas y por poco tiempo (máximo 1 hora). */
#include "net.h"
#include "console.h"
#include "random.h"
#include "sched.h"
#include "timer.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

#define NAME_MAX_LEN  253
#define CACHE_SIZE    16
#define TTL_MIN       30
#define TTL_MAX       3600
#define TIMEOUT_MS    2000
#define TYPE_A        1
#define TYPE_CNAME    5
#define CLASS_IN      1

struct cache_entry {
    char name[NAME_MAX_LEN + 1];
    ip4_t ip;           /* 0: el nombre no existe (respuesta negativa). */
    uint64_t expires;   /* Pulso. */
};
static struct cache_entry cache[CACHE_SIZE];

/* Una pregunta a la vez (como el ping). */
static volatile bool busy;
static struct {
    char name[NAME_MAX_LEN + 1];
    uint16_t id, port;
    ip4_t server;
    volatile int done;   /* 0 esperando, 1 respuesta, -1 no existe, -2 error del servidor. */
    ip4_t ip;
    uint32_t ttl;
} q;

static char lower(char c) {
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

static bool names_equal(const char *a, const char *b) {
    while (*a && lower(*a) == lower(*b)) {
        a++;
        b++;
    }
    return *a == *b;
}

/* Nombre válido: etiquetas de 1 a 63 letras, números, '-' o '_'. Se
 * guarda en minúsculas y sin el punto final. */
static bool clean_name(const char *in, char *out) {
    size_t n = 0, label = 0;
    for (; *in; in++) {
        char c = lower(*in);
        if (c == '.') {
            if (label == 0) return false;
            if (in[1] == '\0') break;     /* "ejemplo.com." */
            label = 0;
        } else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_') {
            if (++label > 63) return false;
        } else {
            return false;
        }
        if (n >= NAME_MAX_LEN) return false;
        out[n++] = c;
    }
    out[n] = '\0';
    return n > 0 && label > 0;
}

/* Lee un nombre en la posición *pos (siguiendo punteros con límite) y
 * deja *pos después del nombre. */
static bool read_name(const uint8_t *p, size_t len, size_t *pos, char *out) {
    size_t i = *pos, n = 0;
    bool jumped = false;
    int jumps = 0;
    for (;;) {
        if (i >= len) return false;
        uint8_t l = p[i];
        if (l == 0) {
            if (!jumped) *pos = i + 1;
            break;
        }
        if ((l & 0xc0) == 0xc0) {
            if (i + 1 >= len || ++jumps > 16) return false;
            size_t target = ((size_t)(l & 0x3f) << 8) | p[i + 1];
            if (!jumped) *pos = i + 2;
            jumped = true;
            i = target;
            continue;
        }
        if ((l & 0xc0) != 0 || i + 1 + l > len || n + l + 1 > NAME_MAX_LEN) return false;
        if (n) out[n++] = '.';
        for (size_t k = 0; k < l; k++) {
            char c = (char)p[i + 1 + k];
            out[n++] = c == '\0' ? '?' : lower(c);
        }
        i += 1 + l;
    }
    out[n] = '\0';
    return true;
}

static void on_reply(struct netif *nif, ip4_t src, uint16_t src_port, ip4_t dst, uint16_t dst_port,
                     const uint8_t *p, size_t len) {
    (void)dst_port;
    (void)nif;
    (void)dst;
    if (q.done || src != q.server || src_port != 53 || len < 12 || net_get16(p) != q.id) {
        return;
    }
    uint16_t flags = net_get16(p + 2);
    if (!(flags & 0x8000) || (flags & 0x7800) != 0 || net_get16(p + 4) != 1) {
        return;   /* No es una respuesta a una pregunta normal. */
    }
    static char name[NAME_MAX_LEN + 1], target[NAME_MAX_LEN + 1];
    size_t pos = 12;
    if (!read_name(p, len, &pos, name) || pos + 4 > len || !names_equal(name, q.name)
     || net_get16(p + pos) != TYPE_A || net_get16(p + pos + 2) != CLASS_IN) {
        return;   /* Contesta otra pregunta: falsa o vieja. */
    }
    pos += 4;
    uint8_t rcode = flags & 0x0f;
    if (rcode == 3) {
        q.ttl = TTL_MIN;
        q.done = -1;
        return;
    }
    if (rcode != 0 || (flags & 0x0200)) {   /* Error o respuesta cortada. */
        q.done = -2;
        return;
    }
    memcpy(target, q.name, sizeof(target));
    uint16_t answers = net_get16(p + 6);
    bool relevant = false;
    for (uint16_t a = 0; a < answers && a < 32; a++) {
        if (!read_name(p, len, &pos, name) || pos + 10 > len) return;   /* Roto: se ignora. */
        uint16_t type = net_get16(p + pos), cls = net_get16(p + pos + 2);
        uint32_t ttl = net_get32(p + pos + 4);
        uint16_t rdlen = net_get16(p + pos + 8);
        pos += 10;
        if (rdlen > len - pos) return;
        if (cls == CLASS_IN && names_equal(name, target)) {
            relevant = true;
            if (type == TYPE_CNAME) {
                size_t cpos = pos;
                if (!read_name(p, len, &cpos, target)) return;
            } else if (type == TYPE_A && rdlen == 4) {
                ip4_t ip = net_get32(p + pos);
                uint8_t first = (uint8_t)(ip >> 24);
                if (ip != 0 && first != 127 && first < 224) {
                    q.ip = ip;
                    q.ttl = ttl;
                    q.done = 1;
                    return;
                }
            }
        }
        pos += rdlen;
    }
    if (answers > 0 && !relevant) {
        return;    /* Nada sobre el nombre preguntado: no se le cree. */
    }
    q.ttl = TTL_MIN;
    q.done = -1;   /* El nombre existe pero no tiene dirección IPv4. */
}

static int cache_lookup(const char *name, ip4_t *out) {
    uint64_t now = timer_ticks();
    for (int i = 0; i < CACHE_SIZE; i++) {
        if (cache[i].expires > now && names_equal(cache[i].name, name)) {
            *out = cache[i].ip;
            return cache[i].ip ? 0 : NET_ENOTFOUND;
        }
    }
    return 1;
}

static void cache_store(const char *name, ip4_t ip, uint32_t ttl) {
    if (ttl < TTL_MIN) ttl = TTL_MIN;
    if (ttl > TTL_MAX) ttl = TTL_MAX;
    int slot = 0;
    for (int i = 0; i < CACHE_SIZE; i++) {
        if (names_equal(cache[i].name, name)) { slot = i; break; }
        if (cache[i].expires < cache[slot].expires) slot = i;
    }
    memcpy(cache[slot].name, name, sizeof(cache[slot].name));
    cache[slot].ip = ip;
    cache[slot].expires = timer_ticks() + (uint64_t)ttl * TIMER_HZ;
}

/* Manda la pregunta desde un puerto al azar. Con el candado tomado. */
static bool send_query(struct netif *nif, ip4_t server) {
    uint16_t rnd[2];
    for (int tries = 0; tries < 8; tries++) {
        random_bytes(rnd, sizeof(rnd));
        uint16_t port = (uint16_t)(49152 + rnd[0] % 16384);
        if (net_udp_listen_locked(port, on_reply)) {
            q.port = port;
            break;
        }
        if (tries == 7) return false;
    }
    q.id = rnd[1];
    q.server = server;
    q.done = 0;
    static uint8_t msg[12 + NAME_MAX_LEN + 2 + 4];
    memset(msg, 0, 12);
    net_put16(msg, q.id);
    net_put16(msg + 2, 0x0100);   /* Pide búsqueda recursiva. */
    net_put16(msg + 4, 1);
    size_t o = 12;
    const char *s = q.name;
    while (*s) {
        size_t l = 0;
        while (s[l] && s[l] != '.') l++;
        msg[o++] = (uint8_t)l;
        memcpy(msg + o, s, l);
        o += l;
        s += l;
        if (*s == '.') s++;
    }
    msg[o++] = 0;
    net_put16(msg + o, TYPE_A);
    net_put16(msg + o + 2, CLASS_IN);
    o += 4;
    return net_udp_send_locked(nif, server, q.port, 53, msg, o);
}

int net_resolve(const char *name, ip4_t *out) {
    if (net_parse_ip(name, out)) {
        return 0;
    }
    static char clean[NAME_MAX_LEN + 1];
    char local[NAME_MAX_LEN + 1];
    while (__atomic_exchange_n(&busy, true, __ATOMIC_ACQUIRE)) {
        thread_sleep_ms(10);
    }
    if (!clean_name(name, clean)) {
        __atomic_store_n(&busy, false, __ATOMIC_RELEASE);
        return NET_EBADNAME;
    }
    memcpy(local, clean, sizeof(local));
    int cached = cache_lookup(local, out);
    if (cached <= 0) {
        __atomic_store_n(&busy, false, __ATOMIC_RELEASE);
        return cached;
    }
    memcpy(q.name, local, sizeof(q.name));
    int result = NET_ENONET;
    /* Hasta dos intentos con cada servidor. */
    for (int attempt = 0; attempt < 4; attempt++) {
        uint64_t f = net_lock_take();
        struct netif *nif = NULL;
        ip4_t server = 0;
        for (int i = 0; i < net_if_count(); i++) {
            struct netif *n = net_if_get(i);
            if (n->ip != 0 && n->dns[0] != 0) {
                nif = n;
                server = n->dns[attempt % 2] ? n->dns[attempt % 2] : n->dns[0];
                break;
            }
        }
        bool sent = nif != NULL && send_query(nif, server);
        net_lock_release(f);
        if (nif == NULL) {
            break;
        }
        result = NET_ETIMEOUT;
        uint64_t deadline = timer_ticks() + TIMEOUT_MS * TIMER_HZ / 1000;
        while (sent && q.done == 0 && timer_ticks() < deadline) {
            thread_sleep_ms(10);
        }
        f = net_lock_take();
        net_udp_unlisten_locked(q.port);
        int done = q.done;
        q.done = 2;   /* Ya no se aceptan respuestas. */
        net_lock_release(f);
        if (done == 1) {
            *out = q.ip;
            cache_store(local, q.ip, q.ttl);
            result = 0;
            break;
        }
        if (done == -1) {
            cache_store(local, 0, TTL_MIN);
            result = NET_ENOTFOUND;
            break;
        }
    }
    __atomic_store_n(&busy, false, __ATOMIC_RELEASE);
    return result;
}

const char *net_resolve_error(int err) {
    switch (err) {
    case NET_ENONET:    return "no hay red o no hay servidor DNS (mira 'red')";
    case NET_ENOTFOUND: return "ese nombre no existe";
    case NET_ETIMEOUT:  return "el servidor no contesto a tiempo";
    case NET_EBADNAME:  return "el nombre tiene caracteres no validos";
    case NET_EREFUSED:  return "la otra computadora rechazo la conexion";
    case NET_ERESET:    return "la conexion se corto";
    case NET_ENOMEM:    return "no hay memoria";
    case NET_ECLOSED:   return "la conexion esta cerrada";
    default:            return "error desconocido";
    }
}

void net_cmd_dns(const char *args) {
    while (*args == ' ') args++;
    if (*args == '\0') {
        kprintf("Uso: dns <nombre>, por ejemplo: dns ejemplo.com\n");
        return;
    }
    ip4_t ip;
    int err = net_resolve(args, &ip);
    if (err != 0) {
        kprintf("No se encontro '%s': %s\n", args, net_resolve_error(err));
        return;
    }
    char a[16];
    net_format_ip(ip, a);
    kprintf("  %s es %s\n", args, a);
}
