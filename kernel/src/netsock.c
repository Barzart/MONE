/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Sockets para los programas de Windows: atiende las llamadas MNET_* de la
 * ws2_32.dll de MONE (ver monenet.h) usando la pila de red del kernel.
 *
 * Cada programa tiene su propia tabla de sockets: un número de otro
 * programa no sirve. Los datos se copian siempre por un búfer del kernel
 * (copy_from_user / copy_to_user), nunca se usa directo un puntero del
 * programa. Las apps aisladas no tienen red. Cuando el programa termina,
 * sus conexiones se cierran solas.
 *
 * Varios hilos del mismo programa pueden usar sockets a la vez (estas
 * llamadas no toman el candado de Windows del proceso): cada socket lleva
 * una cuenta de usos, y se libera cuando nadie lo está usando.
 *
 * UDP: cada socket recibe en un puerto propio elegido al azar (los
 * programas todavía no pueden pedir un puerto fijo, así que no hay
 * servidores). Lo que llega se guarda en una cola corta de tamaño fijo; si
 * está llena, lo nuevo se tira (como hace cualquier sistema con UDP). Solo
 * se aceptan datagramas dirigidos a nuestra dirección (no difusión), y si
 * el programa hizo connect(), solo los de esa dirección y puerto.
 *
 * El cortafuegos (firewall.c) se revisa en cada llamada: si un
 * administrador bloquea un programa, sus sockets dejan de servir enseguida. */
#include "netsock.h"
#include "certstore.h"
#include "crypto.h"
#include "firewall.h"
#include "heap.h"
#include "monenet.h"
#include "net.h"
#include "nt.h"
#include "process.h"
#include "random.h"
#include "sched.h"
#include "spinlock.h"
#include "tls.h"
#include "timer.h"
#include "usercopy.h"

void *memcpy(void *dest, const void *src, size_t n);

#define CHUNK 16384
#define UDP_QUEUE 16          /* Datagramas esperando por socket. */
#define UDP_SOCKS 128         /* Sockets UDP en todo el sistema. */

struct udp_dgram {
    ip4_t ip;
    uint16_t port;
    uint16_t len;
    uint8_t data[MNET_UDP_MAX];
};

/* Socket UDP: lo toca el hilo "red" (al llegar datos) y el programa, siempre
 * con el candado de la red tomado. */
struct udp_sock {
    uint16_t port;            /* Nuestro puerto. */
    ip4_t peer_ip;            /* connect(): solo hablar con él (0 = con cualquiera). */
    uint16_t peer_port;
    uint32_t head, count;
    uint64_t dropped;
    struct udp_dgram queue[UDP_QUEUE];
};

struct ksock {
    int type;                /* 1 = TCP, 2 = UDP. */
    struct tcp_conn *conn;   /* TCP: NULL hasta connect. */
    struct tls *tls;         /* TCP con TLS (MNET_TLS); NULL si va sin cifrar. */
    int tls_starting;        /* 1 mientras se hace el saludo TLS. */
    int wlock;               /* Candado de escritura de TLS (varios hilos). */
    int rlock;               /* Candado de lectura de TLS: un solo hilo descifra a la vez. */
    struct udp_sock *udp;    /* UDP. */
    int refs;                /* La tabla + cada llamada en curso. */
};

static struct spinlock sock_lock;
static struct udp_sock *udp_table[UDP_SOCKS];   /* Con el candado de la red. */

/* Llega un datagrama a un puerto de algún programa (hilo "red", candado tomado). */
static void udp_input(struct netif *nif, ip4_t src, uint16_t src_port, ip4_t dst, uint16_t dst_port,
                      const uint8_t *data, size_t len) {
    if (dst != nif->ip || src_port == 0 || len > MNET_UDP_MAX) return;
    for (int i = 0; i < UDP_SOCKS; i++) {
        struct udp_sock *u = udp_table[i];
        if (u == NULL || u->port != dst_port) continue;
        if (u->peer_ip != 0 && (src != u->peer_ip || src_port != u->peer_port)) return;
        if (u->count == UDP_QUEUE) {
            u->dropped++;
            return;
        }
        struct udp_dgram *d = &u->queue[(u->head + u->count) % UDP_QUEUE];
        d->ip = src;
        d->port = src_port;
        d->len = (uint16_t)len;
        memcpy(d->data, data, len);
        u->count++;
        return;
    }
}

/* Crea un socket UDP con un puerto al azar (49152-65535) libre. */
static struct udp_sock *udp_open(int *err) {
    struct udp_sock *u = kzalloc(sizeof(*u));
    if (u == NULL) {
        *err = MNET_ENOMEM;
        return NULL;
    }
    uint64_t f = net_lock_take();
    int slot = -1;
    for (int i = 0; i < UDP_SOCKS && slot < 0; i++) {
        if (udp_table[i] == NULL) slot = i;
    }
    if (slot >= 0) {
        for (int tries = 0; tries < 32; tries++) {
            uint16_t rnd;
            random_bytes(&rnd, sizeof(rnd));
            uint16_t port = (uint16_t)(49152 + rnd % 16384);
            if (net_udp_listen_locked(port, udp_input)) {
                u->port = port;
                udp_table[slot] = u;
                break;
            }
        }
    }
    net_lock_release(f);
    if (u->port == 0) {
        kfree(u);
        *err = MNET_ETOOMANY;
        return NULL;
    }
    return u;
}

static void udp_free(struct udp_sock *u) {
    uint64_t f = net_lock_take();
    net_udp_unlisten_locked(u->port);
    for (int i = 0; i < UDP_SOCKS; i++) {
        if (udp_table[i] == u) udp_table[i] = NULL;
    }
    net_lock_release(f);
    kfree(u);
}

static bool interrupted(void) {
    struct thread *t = thread_current();
    return t->kill_pending || (t->process != NULL && t->process->terminating);
}

static void put(struct ksock *s) {
    uint64_t f = spin_lock(&sock_lock);
    bool last = --s->refs == 0;
    spin_unlock(&sock_lock, f);
    if (last) {
        if (s->tls != NULL) tls_over_tcp_close(s->tls);   /* Manda el aviso de cierre. */
        if (s->conn != NULL) tcp_close(s->conn);
        if (s->udp != NULL) udp_free(s->udp);
        kfree(s);
    }
}

static struct ksock *get(struct process *p, uint32_t id) {
    if (id == 0 || id > MNET_MAX_SOCKETS) return NULL;
    uint64_t f = spin_lock(&sock_lock);
    struct ksock *s = p->sockets[id - 1];
    if (s != NULL) s->refs++;
    spin_unlock(&sock_lock, f);
    return s;
}

static int32_t do_socket(struct process *p, struct mnet_req *r) {
    if (r->type != 1 && r->type != 2) return MNET_EPROTO;
    struct ksock *s = kzalloc(sizeof(*s));
    if (s == NULL) return MNET_ENOMEM;
    s->refs = 1;
    s->type = r->type;
    if (s->type == 2) {
        int err;
        s->udp = udp_open(&err);
        if (s->udp == NULL) {
            kfree(s);
            return err;
        }
    }
    uint64_t f = spin_lock(&sock_lock);
    for (uint32_t i = 0; i < MNET_MAX_SOCKETS; i++) {
        if (p->sockets[i] == NULL) {
            p->sockets[i] = s;
            spin_unlock(&sock_lock, f);
            return (int32_t)(i + 1);
        }
    }
    spin_unlock(&sock_lock, f);
    if (s->udp != NULL) udp_free(s->udp);
    kfree(s);
    return MNET_ETOOMANY;
}

static int32_t do_close(struct process *p, uint32_t id) {
    if (id == 0 || id > MNET_MAX_SOCKETS) return MNET_EBADF;
    uint64_t f = spin_lock(&sock_lock);
    struct ksock *s = p->sockets[id - 1];
    p->sockets[id - 1] = NULL;
    spin_unlock(&sock_lock, f);
    if (s == NULL) return MNET_EBADF;
    put(s);
    return 0;
}

static int32_t do_connect(struct ksock *s, struct mnet_req *r) {
    uint64_t f = spin_lock(&sock_lock);
    bool busy = s->conn != NULL;
    spin_unlock(&sock_lock, f);
    if (busy) return MNET_EISCONN;
    if (r->port == 0 || r->ip == 0 || r->ip == 0xffffffffu) return MNET_EINVAL;
    int err;
    struct tcp_conn *c = tcp_connect_start(r->ip, r->port, &err);
    if (c == NULL) return err;
    f = spin_lock(&sock_lock);
    if (s->conn != NULL) {          /* Otro hilo conectó a la vez. */
        spin_unlock(&sock_lock, f);
        tcp_close(c);
        return MNET_EISCONN;
    }
    s->conn = c;
    spin_unlock(&sock_lock, f);
    if (r->flags & MNET_NONBLOCK) {
        return MNET_EWOULDBLOCK;   /* Sigue conectando; MNET_POLL dirá cuándo terminó. */
    }
    uint32_t timeout = r->timeout_ms == 0 || r->timeout_ms > 75000 ? 75000 : r->timeout_ms;
    uint64_t deadline = timer_ticks() + (uint64_t)timeout * TIMER_HZ / 1000;
    for (;;) {
        int st = tcp_status(c);
        if (!(st & TCP_ST_CONNECTING)) {
            if (st & TCP_ST_ERROR) return tcp_error(c);
            return 0;
        }
        if (interrupted()) return MNET_EINTR;
        if (timer_ticks() >= deadline) return MNET_ETIMEOUT;
        thread_sleep_ms(10);
    }
}

static int32_t do_send(struct ksock *s, struct mnet_req *r) {
    if (s->conn == NULL) return MNET_ENOTCONN;
    uint8_t *buf = kmalloc(CHUNK);
    if (buf == NULL) return MNET_ENOMEM;
    uint32_t done = 0;
    int32_t result = 0;
    while (done < r->len) {
        uint32_t n = r->len - done < CHUNK ? r->len - done : CHUNK;
        if (!copy_from_user(buf, r->buf + done, n)) {
            result = MNET_EFAULT;
            break;
        }
        uint32_t queued = 0;
        while (queued < n) {
            int64_t w = tcp_try_write(s->conn, buf + queued, n - queued);
            if (w < 0) {
                result = (int32_t)w;
                break;
            }
            queued += (uint32_t)w;
            if (queued < n) {
                if (r->flags & MNET_NONBLOCK) break;
                if (interrupted()) {
                    result = MNET_EINTR;
                    break;
                }
                thread_sleep_ms(10);   /* Búfer lleno: esperar a que confirmen. */
            }
        }
        done += queued;
        if (result != 0 || queued < n) break;
    }
    kfree(buf);
    if (done > 0) return (int32_t)done;
    if (result == 0 && (r->flags & MNET_NONBLOCK)) return MNET_EWOULDBLOCK;
    return result;
}

static int32_t do_recv(struct ksock *s, struct mnet_req *r) {
    if (s->conn == NULL) return MNET_ENOTCONN;
    uint32_t want = r->len < CHUNK * 4 ? r->len : CHUNK * 4;
    if (want == 0) return 0;
    uint8_t *buf = kmalloc(want);
    if (buf == NULL) return MNET_ENOMEM;
    uint64_t deadline = r->timeout_ms == MNET_FOREVER ? UINT64_MAX
                      : timer_ticks() + (uint64_t)r->timeout_ms * TIMER_HZ / 1000;
    int32_t result;
    for (;;) {
        int64_t n = tcp_read(s->conn, buf, want, 0);
        if (n != NET_ETIMEOUT) {
            if (n > 0 && !copy_to_user(r->buf, buf, (size_t)n)) {
                result = MNET_EFAULT;   /* Lo leído se pierde: el programa pasó un búfer malo. */
            } else {
                result = (int32_t)n;
            }
            break;
        }
        if (r->flags & MNET_NONBLOCK) {
            result = MNET_EWOULDBLOCK;
            break;
        }
        if (interrupted()) {
            result = MNET_EINTR;
            break;
        }
        if (timer_ticks() >= deadline) {
            result = MNET_ETIMEOUT;
            break;
        }
        thread_sleep_ms(10);
    }
    kfree(buf);
    return result;
}

/* ---- TLS ---- */

static void wlock(void *ctx) {
    struct ksock *s = ctx;
    while (__atomic_exchange_n(&s->wlock, 1, __ATOMIC_ACQUIRE)) thread_sleep_ms(1);
}

static void wunlock(void *ctx) {
    struct ksock *s = ctx;
    __atomic_store_n(&s->wlock, 0, __ATOMIC_RELEASE);
}

static int32_t do_tls(struct ksock *s, struct mnet_req *r) {
    if (s->conn == NULL) return MNET_ENOTCONN;
    int st = tcp_status(s->conn);
    if (st & TCP_ST_CONNECTING) return MNET_ENOTCONN;
    if (st & TCP_ST_ERROR) return MNET_ERESET;
    char host[256];
    if (r->len == 0 || r->len >= sizeof(host)) return MNET_EBADNAME;
    if (!copy_from_user(host, r->buf, r->len)) return MNET_EFAULT;
    host[r->len] = '\0';
    for (uint32_t i = 0; i < r->len; i++) {
        char c = host[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-';
        if (!ok) return MNET_EBADNAME;
    }
    /* Un solo saludo por socket, aunque dos hilos lo pidan a la vez. */
    if (__atomic_exchange_n(&s->tls_starting, 1, __ATOMIC_ACQUIRE) || s->tls != NULL) return MNET_EISCONN;
    int err, cert_err;
    struct tls *t = tls_over_tcp(s->conn, host, wlock, wunlock, s, &err, &cert_err);
    if (t == NULL) {
        __atomic_store_n(&s->tls_starting, 0, __ATOMIC_RELEASE);
        if (err == TLS_ECERT) {
            r->flags = (uint32_t)-cert_err;
            return MNET_ECERT;
        }
        if (err == TLS_EOLD) return MNET_ETLSOLD;
        if (err == TLS_ENOMEM) return MNET_ENOMEM;
        if (err == TLS_ETIMEOUT) return MNET_ETIMEOUT;
        return MNET_ETLS;
    }
    __atomic_store_n(&s->tls, t, __ATOMIC_RELEASE);
    return 0;
}

static int32_t tls_errno(int64_t e) {
    if (e == TLS_ETRUNC || e == TLS_EIO) return MNET_ERESET;
    if (e == TLS_ENOMEM) return MNET_ENOMEM;
    return MNET_ETLS;
}

static int32_t tls_send(struct ksock *s, struct mnet_req *r) {
    uint8_t *buf = kmalloc(CHUNK);
    if (buf == NULL) return MNET_ENOMEM;
    uint32_t done = 0;
    int32_t result = 0;
    while (done < r->len) {
        uint32_t n = r->len - done < CHUNK ? r->len - done : CHUNK;
        if (!copy_from_user(buf, r->buf + done, n)) {
            result = MNET_EFAULT;
            break;
        }
        int64_t w = tls_write(s->tls, buf, n);
        if (w < 0) {
            result = tls_errno(w);
            break;
        }
        done += n;
    }
    crypto_wipe(buf, CHUNK);
    kfree(buf);
    return done > 0 ? (int32_t)done : result;
}

static int32_t tls_recv(struct ksock *s, struct mnet_req *r) {
    uint32_t want = r->len < CHUNK ? r->len : CHUNK;
    if (want == 0) return 0;
    uint8_t *buf = kmalloc(want);
    if (buf == NULL) return MNET_ENOMEM;
    uint64_t deadline = r->timeout_ms == MNET_FOREVER ? UINT64_MAX
                      : timer_ticks() + (uint64_t)r->timeout_ms * TIMER_HZ / 1000;
    int32_t result;
    for (;;) {
        /* Si ya hay algo en camino, tls_read espera el resto del registro. */
        while (__atomic_exchange_n(&s->rlock, 1, __ATOMIC_ACQUIRE)) {
            if (interrupted()) {
                kfree(buf);
                return MNET_EINTR;
            }
            thread_sleep_ms(1);
        }
        int64_t n = tls_read(s->tls, buf, want, (r->flags & MNET_NONBLOCK) ? 0 : 50);
        __atomic_store_n(&s->rlock, 0, __ATOMIC_RELEASE);
        if (n != TLS_ETIMEOUT) {
            if (n > 0 && !copy_to_user(r->buf, buf, (size_t)n)) result = MNET_EFAULT;
            else result = n >= 0 ? (int32_t)n : tls_errno(n);
            break;
        }
        if (r->flags & MNET_NONBLOCK) {
            result = MNET_EWOULDBLOCK;
            break;
        }
        if (interrupted()) {
            result = MNET_EINTR;
            break;
        }
        if (timer_ticks() >= deadline) {
            result = MNET_ETIMEOUT;
            break;
        }
    }
    crypto_wipe(buf, want);
    kfree(buf);
    return result;
}

/* ---- UDP ---- */

static bool udp_dest_ok(ip4_t ip, uint16_t port) {
    /* Nada de difusión ni multidifusión (todavía no hay SO_BROADCAST). */
    return port != 0 && ip != 0 && ip < 0xe0000000u && (ip & 0xff) != 0xff;
}

static int32_t udp_connect(struct ksock *s, struct mnet_req *r) {
    if (r->ip == 0 && r->port == 0) {          /* AF_UNSPEC: deshacer el connect. */
        uint64_t f = net_lock_take();
        s->udp->peer_ip = 0;
        s->udp->peer_port = 0;
        net_lock_release(f);
        return 0;
    }
    if (!udp_dest_ok(r->ip, r->port)) return MNET_EINVAL;
    uint64_t f = net_lock_take();
    s->udp->peer_ip = r->ip;
    s->udp->peer_port = r->port;
    /* Lo que llegó antes de otro lado ya no es para este socket. */
    s->udp->count = 0;
    net_lock_release(f);
    return 0;
}

static int32_t udp_send(struct ksock *s, struct mnet_req *r, bool to_peer) {
    struct udp_sock *u = s->udp;
    if (r->len > MNET_UDP_MAX) return MNET_EMSGSIZE;
    uint8_t *buf = kmalloc(r->len > 0 ? r->len : 1);
    if (buf == NULL) return MNET_ENOMEM;
    if (r->len > 0 && !copy_from_user(buf, r->buf, r->len)) {
        kfree(buf);
        return MNET_EFAULT;
    }
    uint64_t f = net_lock_take();
    ip4_t ip = r->ip;
    uint16_t port = r->port;
    int32_t result;
    if (to_peer || (ip == 0 && port == 0)) {
        ip = u->peer_ip;
        port = u->peer_port;
    } else if (u->peer_ip != 0 && (ip != u->peer_ip || port != u->peer_port)) {
        ip = 0;   /* Conectado a otro: Windows dice WSAEISCONN. */
        port = 1;
    }
    if (ip == 0 && port == 0) {
        result = MNET_ENOTCONN;
    } else if (ip == 0) {
        result = MNET_EISCONN;
    } else if (!udp_dest_ok(ip, port)) {
        result = MNET_EINVAL;
    } else {
        struct netif *nif = net_route_locked(ip);
        if (nif == NULL) {
            result = MNET_ENONET;
        } else {
            /* Si falta la MAC, el paquete espera la respuesta ARP; si no
             * llega, se pierde, como cualquier datagrama. */
            net_udp_send_locked(nif, ip, u->port, port, buf, r->len);
            result = (int32_t)r->len;
        }
    }
    net_lock_release(f);
    kfree(buf);
    return result;
}

static int32_t udp_recv(struct ksock *s, struct mnet_req *r) {
    struct udp_sock *u = s->udp;
    uint8_t *buf = kmalloc(MNET_UDP_MAX);
    if (buf == NULL) return MNET_ENOMEM;
    uint64_t deadline = r->timeout_ms == MNET_FOREVER ? UINT64_MAX
                      : timer_ticks() + (uint64_t)r->timeout_ms * TIMER_HZ / 1000;
    int32_t result;
    for (;;) {
        uint64_t f = net_lock_take();
        if (u->count > 0) {
            struct udp_dgram *d = &u->queue[u->head];
            r->ip = d->ip;
            r->port = d->port;
            uint32_t total = d->len;
            memcpy(buf, d->data, total);
            u->head = (u->head + 1) % UDP_QUEUE;
            u->count--;
            net_lock_release(f);
            uint32_t n = total < r->len ? total : r->len;
            r->len = total;
            if (n > 0 && !copy_to_user(r->buf, buf, n)) {
                result = MNET_EFAULT;
            } else {
                result = n < total ? MNET_EMSGSIZE : (int32_t)n;   /* Lo que no cupo se pierde. */
            }
            break;
        }
        net_lock_release(f);
        if (r->flags & MNET_NONBLOCK) {
            result = MNET_EWOULDBLOCK;
            break;
        }
        if (interrupted()) {
            result = MNET_EINTR;
            break;
        }
        if (timer_ticks() >= deadline) {
            result = MNET_ETIMEOUT;
            break;
        }
        thread_sleep_ms(10);
    }
    kfree(buf);
    return result;
}

static int32_t udp_poll(struct ksock *s) {
    uint64_t f = net_lock_take();
    int32_t r = MNET_POLL_WRITE | (s->udp->count > 0 ? MNET_POLL_READ : 0);
    net_lock_release(f);
    return r;
}

static int32_t udp_info(struct ksock *s, struct mnet_req *r) {
    uint64_t f = net_lock_take();
    struct netif *nif = net_route_locked(s->udp->peer_ip != 0 ? s->udp->peer_ip : 0x08080808u);
    r->local_ip = nif != NULL ? nif->ip : 0;
    r->local_port = s->udp->port;
    r->ip = s->udp->peer_ip;
    r->port = s->udp->peer_port;
    net_lock_release(f);
    return 0;
}

static int32_t do_resolve(struct mnet_req *r) {
    char name[256];
    if (r->len == 0 || r->len >= sizeof(name)) return MNET_EBADNAME;
    if (!copy_from_user(name, r->buf, r->len)) return MNET_EFAULT;
    name[r->len] = '\0';
    ip4_t ip;
    int err = net_resolve(name, &ip);
    if (err != 0) return err;
    r->ip = ip;
    return 0;
}

static int32_t do_poll(struct ksock *s) {
    if (s->conn == NULL) return 0;
    int st = tcp_status(s->conn);
    int32_t r = 0;
    if (st & TCP_ST_CONNECTING) return MNET_POLL_PENDING;
    if (st & TCP_ST_READABLE) r |= MNET_POLL_READ;
    if (s->tls != NULL && tls_pending(s->tls)) r |= MNET_POLL_READ;
    if (st & TCP_ST_WRITABLE) r |= MNET_POLL_WRITE;
    if (st & TCP_ST_ERROR) r |= MNET_POLL_ERROR;
    return r;
}

ntstatus net_socket_call(uint32_t code, uint64_t args) {
    struct process *p = process_current();
    if (p == NULL) return (ntstatus)MNET_EINVAL;
    struct mnet_req r;
    if (!copy_from_user(&r, args, sizeof(r))) return (ntstatus)MNET_EFAULT;
    if (code == MNET_CLOSE) {
        return (ntstatus)do_close(p, r.id);   /* Cerrar siempre se puede. */
    }
    if (p->isolated || firewall_denies(p)) {
        return (ntstatus)MNET_EDENIED;   /* Apps aisladas o bloqueadas: sin red. */
    }
    int32_t result;
    switch (code) {
    case MNET_SOCKET:
        return (ntstatus)do_socket(p, &r);
    case MNET_RESOLVE:
        result = do_resolve(&r);
        if (result == 0 && !copy_to_user(args, &r, sizeof(r))) result = MNET_EFAULT;
        return (ntstatus)result;
    default:
        break;
    }
    struct ksock *s = get(p, r.id);
    if (s == NULL) return (ntstatus)MNET_EBADF;
    if (s->type == 2) {
        switch (code) {
        case MNET_CONNECT:  result = udp_connect(s, &r); break;
        case MNET_SEND:     result = udp_send(s, &r, true); break;
        case MNET_SENDTO:   result = udp_send(s, &r, false); break;
        case MNET_RECV:
        case MNET_RECVFROM:
            result = udp_recv(s, &r);
            if (code == MNET_RECVFROM && (result >= 0 || result == MNET_EMSGSIZE)
             && !copy_to_user(args, &r, sizeof(r))) {
                result = MNET_EFAULT;
            }
            break;
        case MNET_SHUTDOWN: result = 0; break;
        case MNET_POLL:     result = udp_poll(s); break;
        case MNET_INFO:
            result = udp_info(s, &r);
            if (!copy_to_user(args, &r, sizeof(r))) result = MNET_EFAULT;
            break;
        default:            result = MNET_EINVAL; break;
        }
        put(s);
        return (ntstatus)result;
    }
    switch (code) {
    case MNET_CONNECT:  result = do_connect(s, &r); break;
    case MNET_SEND:
    case MNET_SENDTO:   /* TCP: la dirección no cuenta. */
        result = s->tls != NULL ? tls_send(s, &r) : do_send(s, &r);
        break;
    case MNET_RECV:
    case MNET_RECVFROM:
        result = s->tls != NULL ? tls_recv(s, &r) : do_recv(s, &r);
        break;
    case MNET_TLS:
        result = do_tls(s, &r);
        if (result == MNET_ECERT && !copy_to_user(args, &r, sizeof(r))) result = MNET_EFAULT;
        break;
    case MNET_SHUTDOWN:
        if (s->conn == NULL) {
            result = MNET_ENOTCONN;
        } else {
            tcp_shutdown_send(s->conn);
            result = 0;
        }
        break;
    case MNET_POLL:     result = do_poll(s); break;
    case MNET_INFO:
        if (s->conn == NULL) {
            result = MNET_ENOTCONN;
        } else {
            ip4_t lip;
            tcp_local(s->conn, &lip, &r.local_port);
            r.local_ip = lip;
            result = copy_to_user(args, &r, sizeof(r)) ? 0 : MNET_EFAULT;
        }
        break;
    default:            result = MNET_EINVAL; break;
    }
    put(s);
    return (ntstatus)result;
}

void net_sockets_cleanup(struct process *p) {
    for (uint32_t i = 1; i <= MNET_MAX_SOCKETS; i++) {
        do_close(p, i);
    }
}
