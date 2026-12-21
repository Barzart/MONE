/* SPDX-License-Identifier: GPL-2.0-or-later */
/* TCP (RFC 9293), solo conexiones de salida: MONE abre conexiones (para
 * descargar, y luego para los programas) pero no escucha en ningún puerto.
 *
 * Sencillo a propósito:
 *   - los segmentos que llegan fuera de orden se descartan y se pide de
 *     nuevo lo que falta (con un ACK repetido); la otra parte los reenvía;
 *   - si algo que mandamos no se confirma a tiempo se vuelve a mandar
 *     todo desde lo último confirmado, esperando el doble cada vez;
 *   - búfer de recepción de 64 KiB (la ventana) y de envío de 16 KiB.
 *
 * Seguridad (contra quien intenta meter datos o cortar conexiones ajenas):
 *   - número de secuencia inicial y puerto local al azar;
 *   - un RST solo se acepta si trae exactamente el número esperado
 *     (RFC 5961); un SYN en una conexión abierta no la reinicia;
 *   - un ACK de algo que nunca mandamos se descarta;
 *   - a un puerto sin conexión no se contesta nada (no se revela nada). */
#include "net.h"
#include "console.h"
#include "heap.h"
#include "random.h"
#include "sched.h"
#include "timer.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);
void *memmove(void *dest, const void *src, size_t n);

#define TCP_HDR     20
#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10

#define MAX_CONNS   16
#define RBUF        65536
#define SBUF        16384
#define MSS_LOCAL   (NET_MTU - 20 - TCP_HDR)
#define RTO_START   (TIMER_HZ)          /* 1 s */
#define RTO_MAX     (30 * TIMER_HZ)
#define MAX_RETRIES 8
#define TIME_WAIT_TICKS (2 * TIMER_HZ)
#define ORPHAN_TICKS    (30 * TIMER_HZ) /* Cerrada por el programa y sin terminar: se corta. */

enum tcp_state {
    TCP_CLOSED, TCP_SYN_SENT, TCP_ESTABLISHED, TCP_FIN_WAIT_1, TCP_FIN_WAIT_2,
    TCP_CLOSE_WAIT, TCP_CLOSING, TCP_LAST_ACK, TCP_TIME_WAIT,
};

static const char *const state_names[] = {
    "cerrada", "conectando", "abierta", "cerrando (1)", "cerrando (2)",
    "la otra parte termino", "cerrando", "ultimo aviso", "esperando",
};

struct tcp_conn {
    volatile enum tcp_state state;
    volatile int error;
    bool orphan;            /* El programa ya la cerró: se libera sola. */
    struct netif *nif;
    ip4_t remote;
    uint16_t lport, rport;

    uint32_t iss, snd_una, snd_nxt, snd_wnd;
    uint32_t irs, rcv_nxt;
    uint16_t mss;

    uint8_t *sbuf;          /* sbuf[0] es el byte snd_una (si el SYN ya se confirmó). */
    uint32_t slen;          /* Bytes esperando confirmación o por mandar. */
    uint32_t ssent;         /* De ellos, cuántos ya salieron. */
    bool fin_wanted, fin_sent;

    uint8_t *rbuf;
    uint32_t rhead, rlen;
    volatile bool peer_fin;
    uint32_t last_wnd;      /* Ventana anunciada en el último segmento. */

    bool ack_now;
    uint32_t rto, retries;
    uint64_t rtx_at;        /* 0: sin reloj de reenvío. */
    uint64_t timer_at;      /* TIME_WAIT o huérfana: cuándo se libera. */
};

static struct tcp_conn *conns[MAX_CONNS];

static inline bool seq_lt(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }
static inline bool seq_le(uint32_t a, uint32_t b) { return (int32_t)(a - b) <= 0; }

static uint32_t csum_add(uint32_t sum, const uint8_t *p, size_t len) {
    while (len > 1) {
        sum += (uint32_t)((p[0] << 8) | p[1]);
        p += 2;
        len -= 2;
    }
    if (len) sum += (uint32_t)(p[0] << 8);
    return sum;
}

static uint16_t csum_finish(uint32_t sum) {
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)~sum;
}

static uint32_t pseudo_sum(ip4_t src, ip4_t dst, size_t len) {
    uint8_t ps[12];
    net_put32(ps, src);
    net_put32(ps + 4, dst);
    ps[8] = 0;
    ps[9] = 6;
    net_put16(ps + 10, (uint16_t)len);
    return csum_add(0, ps, 12);
}

static uint32_t free_window(struct tcp_conn *c) {
    uint32_t w = RBUF - c->rlen;
    return w > 65535 ? 65535 : w;
}

static void send_segment(struct tcp_conn *c, uint32_t seq, uint8_t flags, const uint8_t *data, size_t len) {
    uint8_t h[TCP_HDR + 4];
    size_t hlen = TCP_HDR;
    net_put16(h, c->lport);
    net_put16(h + 2, c->rport);
    net_put32(h + 4, seq);
    net_put32(h + 8, (flags & F_ACK) ? c->rcv_nxt : 0);
    if (flags & F_SYN) {
        hlen += 4;
        h[20] = 2;   /* Opción MSS. */
        h[21] = 4;
        net_put16(h + 22, MSS_LOCAL);
    }
    h[12] = (uint8_t)((hlen / 4) << 4);
    h[13] = flags;
    c->last_wnd = free_window(c);
    net_put16(h + 14, (uint16_t)c->last_wnd);
    net_put16(h + 16, 0);
    net_put16(h + 18, 0);
    uint32_t sum = pseudo_sum(c->nif->ip, c->remote, hlen + len);
    sum = csum_add(csum_add(sum, h, hlen), data, len);
    net_put16(h + 16, csum_finish(sum));
    net_ip_send_locked(c->nif, c->nif->ip, c->remote, 6, h, hlen, data, len);
}

static void arm_rtx(struct tcp_conn *c) {
    if (c->rtx_at == 0) c->rtx_at = timer_ticks() + c->rto;
}

/* Manda lo que se pueda: datos nuevos dentro de la ventana, el FIN, o un ACK. */
static void output(struct tcp_conn *c) {
    if (c->state == TCP_SYN_SENT) {
        if (c->snd_nxt == c->iss) {
            send_segment(c, c->iss, F_SYN, NULL, 0);
            c->snd_nxt = c->iss + 1;
            arm_rtx(c);
        }
        return;
    }
    if (c->state == TCP_CLOSED || c->state == TCP_TIME_WAIT) {
        if (c->ack_now && c->state == TCP_TIME_WAIT) send_segment(c, c->snd_nxt, F_ACK, NULL, 0);
        c->ack_now = false;
        return;
    }
    bool sent_any = false;
    uint32_t wnd = c->snd_wnd ? c->snd_wnd : 1;   /* Con ventana 0, se tantea 1 byte. */
    while (c->ssent < c->slen && c->ssent < wnd) {
        uint32_t n = c->slen - c->ssent;
        if (n > c->mss) n = c->mss;
        if (n > wnd - c->ssent) n = wnd - c->ssent;
        uint8_t flags = F_ACK | (c->ssent + n == c->slen ? F_PSH : 0);
        send_segment(c, c->snd_una + c->ssent, flags, c->sbuf + c->ssent, n);
        c->ssent += n;
        c->snd_nxt = c->snd_una + c->ssent;
        sent_any = true;
    }
    if (c->fin_wanted && !c->fin_sent && c->ssent == c->slen) {
        send_segment(c, c->snd_una + c->slen, F_FIN | F_ACK, NULL, 0);
        c->fin_sent = true;
        c->snd_nxt = c->snd_una + c->slen + 1;
        sent_any = true;
    }
    if (sent_any) {
        arm_rtx(c);
    } else if (c->ack_now) {
        send_segment(c, c->snd_nxt, F_ACK, NULL, 0);
    }
    c->ack_now = false;
}

static void finish(struct tcp_conn *c, int error) {
    c->state = TCP_CLOSED;
    if (error && !c->error) c->error = error;
    c->rtx_at = 0;
}

static struct tcp_conn *find(ip4_t remote, uint16_t rport, uint16_t lport) {
    for (int i = 0; i < MAX_CONNS; i++) {
        struct tcp_conn *c = conns[i];
        if (c && c->state != TCP_CLOSED && c->remote == remote && c->rport == rport && c->lport == lport) {
            return c;
        }
    }
    return NULL;
}

/* Lo que nuestro FIN, ya confirmado, cambia. */
static void our_fin_acked(struct tcp_conn *c) {
    if (c->state == TCP_FIN_WAIT_1) {
        c->state = TCP_FIN_WAIT_2;
    } else if (c->state == TCP_CLOSING) {
        c->state = TCP_TIME_WAIT;
        c->timer_at = timer_ticks() + TIME_WAIT_TICKS;
    } else if (c->state == TCP_LAST_ACK) {
        finish(c, 0);
    }
}

void tcp_input_locked(struct netif *nif, ip4_t src, const uint8_t *p, size_t len) {
    if (len < TCP_HDR) {
        nif->rx_dropped++;
        return;
    }
    size_t hlen = (size_t)(p[12] >> 4) * 4;
    if (hlen < TCP_HDR || hlen > len || csum_finish(csum_add(pseudo_sum(src, nif->ip, len), p, len)) != 0) {
        nif->rx_dropped++;
        return;
    }
    struct tcp_conn *c = find(src, net_get16(p), net_get16(p + 2));
    if (c == NULL || c->nif != nif) {
        nif->rx_dropped++;   /* Nadie escucha: silencio. */
        return;
    }
    uint32_t seq = net_get32(p + 4), ack = net_get32(p + 8);
    uint8_t flags = p[13];
    uint32_t wnd = net_get16(p + 14);
    const uint8_t *data = p + hlen;
    size_t dlen = len - hlen;

    if (c->state == TCP_SYN_SENT) {
        if (!(flags & F_ACK) || ack != c->iss + 1) {
            return;   /* No confirma nuestro SYN: falso o viejo. */
        }
        if (flags & F_RST) {
            finish(c, NET_EREFUSED);
            return;
        }
        if (!(flags & F_SYN)) return;
        c->irs = seq;
        c->rcv_nxt = seq + 1;
        c->snd_una = ack;
        c->snd_nxt = ack;
        c->snd_wnd = wnd;
        /* Opciones: solo interesa el MSS, leído sin salirse. */
        for (size_t i = TCP_HDR; i < hlen;) {
            uint8_t kind = p[i];
            if (kind == 0) break;
            if (kind == 1) { i++; continue; }
            if (i + 1 >= hlen || p[i + 1] < 2 || i + p[i + 1] > hlen) break;
            if (kind == 2 && p[i + 1] == 4) {
                uint16_t m = net_get16(p + i + 2);
                if (m >= 64 && m < c->mss) c->mss = m;
            }
            i += p[i + 1];
        }
        c->state = TCP_ESTABLISHED;
        c->rtx_at = 0;
        c->retries = 0;
        c->rto = RTO_START;
        c->ack_now = true;
        output(c);
        return;
    }

    /* ¿Cae el segmento en nuestra ventana de recepción? */
    uint32_t rwnd = free_window(c);
    if (rwnd < c->last_wnd) rwnd = c->last_wnd;
    bool acceptable = dlen == 0 && !(flags & (F_SYN | F_FIN))
        ? seq_le(c->rcv_nxt, seq) && seq_le(seq, c->rcv_nxt + rwnd)
        : seq_lt(seq + (uint32_t)dlen + ((flags & F_FIN) ? 1 : 0), c->rcv_nxt + rwnd + 1)
          && seq_lt(c->rcv_nxt, seq + (uint32_t)dlen + 1 + ((flags & F_FIN) ? 1 : 0));

    if (flags & F_RST) {
        if (seq == c->rcv_nxt) {
            finish(c, NET_ERESET);
        } else if (acceptable) {
            c->ack_now = true;   /* "ACK de desafío": un RST de verdad vendrá con el número exacto. */
            output(c);
        }
        return;
    }
    if (flags & F_SYN) {
        c->ack_now = true;       /* Un SYN aquí no reinicia nada. */
        output(c);
        return;
    }
    if (!acceptable) {
        if (c->state != TCP_CLOSED) {
            c->ack_now = true;   /* Viejo o fuera de la ventana: recordarle dónde vamos. */
            output(c);
        }
        return;
    }
    if (!(flags & F_ACK)) return;

    if (seq_lt(c->snd_nxt, ack)) {
        c->ack_now = true;       /* Confirma algo que no mandamos. */
        output(c);
        return;
    }
    if (seq_lt(c->snd_una, ack)) {
        uint32_t acked = ack - c->snd_una;
        uint32_t data_acked = acked > c->slen ? c->slen : acked;
        memmove(c->sbuf, c->sbuf + data_acked, c->slen - data_acked);
        c->slen -= data_acked;
        c->ssent = c->ssent > data_acked ? c->ssent - data_acked : 0;
        c->snd_una = ack;
        c->retries = 0;
        c->rto = RTO_START;
        c->rtx_at = 0;
        if (c->snd_una != c->snd_nxt) arm_rtx(c);
        if (c->fin_sent && ack == c->snd_nxt) our_fin_acked(c);
    }
    if (seq_le(c->snd_una, ack)) c->snd_wnd = wnd;

    /* Datos: solo los que siguen en orden (se recorta lo ya recibido). */
    if (dlen > 0 && (c->state == TCP_ESTABLISHED || c->state == TCP_FIN_WAIT_1 || c->state == TCP_FIN_WAIT_2)) {
        if (seq_lt(seq, c->rcv_nxt)) {
            uint32_t skip = c->rcv_nxt - seq;
            if (skip >= dlen) {
                dlen = 0;
            } else {
                data += skip;
                dlen -= skip;
                seq = c->rcv_nxt;
            }
        }
        if (dlen > 0 && seq == c->rcv_nxt) {
            size_t room = RBUF - c->rlen;
            size_t n = dlen < room ? dlen : room;
            for (size_t i = 0; i < n; i++) {
                c->rbuf[(c->rhead + c->rlen + i) % RBUF] = data[i];
            }
            c->rlen += (uint32_t)n;
            c->rcv_nxt += (uint32_t)n;
            if (n < dlen) flags &= (uint8_t)~F_FIN;   /* El FIN venía después de lo que no cupo. */
        }
        c->ack_now = true;
    }
    if ((flags & F_FIN) && seq + (uint32_t)dlen == c->rcv_nxt && !c->peer_fin) {
        c->rcv_nxt++;
        c->peer_fin = true;
        c->ack_now = true;
        if (c->state == TCP_ESTABLISHED) {
            c->state = TCP_CLOSE_WAIT;
        } else if (c->state == TCP_FIN_WAIT_1) {
            c->state = TCP_CLOSING;
        } else if (c->state == TCP_FIN_WAIT_2) {
            c->state = TCP_TIME_WAIT;
            c->timer_at = timer_ticks() + TIME_WAIT_TICKS;
        }
    }
    output(c);
}

static void release(int i) {
    kfree(conns[i]->sbuf);
    kfree(conns[i]->rbuf);
    kfree(conns[i]);
    conns[i] = NULL;
}

void tcp_tick_locked(uint64_t now) {
    for (int i = 0; i < MAX_CONNS; i++) {
        struct tcp_conn *c = conns[i];
        if (c == NULL) continue;
        if (c->state == TCP_TIME_WAIT && now >= c->timer_at) {
            finish(c, 0);
        }
        if (c->orphan && c->state != TCP_CLOSED && now >= c->timer_at) {
            send_segment(c, c->snd_nxt, F_RST | F_ACK, NULL, 0);
            finish(c, NET_ERESET);
        }
        if (c->state == TCP_CLOSED) {
            if (c->orphan) release(i);
            continue;
        }
        if (c->rtx_at != 0 && now >= c->rtx_at) {
            if (++c->retries > MAX_RETRIES) {
                send_segment(c, c->snd_nxt, F_RST | F_ACK, NULL, 0);
                finish(c, NET_ETIMEOUT);
                continue;
            }
            /* Reenviar todo desde lo último confirmado. */
            c->rto = c->rto * 2 > RTO_MAX ? RTO_MAX : c->rto * 2;
            c->rtx_at = 0;
            if (c->state == TCP_SYN_SENT) {
                c->snd_nxt = c->iss;
            } else {
                c->ssent = 0;
                c->snd_nxt = c->snd_una;
                c->fin_sent = false;
            }
            output(c);
        }
    }
}

struct tcp_conn *tcp_connect_start(ip4_t dst, uint16_t port, int *err) {
    struct tcp_conn *c = kzalloc(sizeof(*c));
    uint8_t *sbuf = kmalloc(SBUF), *rbuf = kmalloc(RBUF);
    if (c == NULL || sbuf == NULL || rbuf == NULL) {
        kfree(c);
        kfree(sbuf);
        kfree(rbuf);
        *err = NET_ENOMEM;
        return NULL;
    }
    c->sbuf = sbuf;
    c->rbuf = rbuf;
    c->remote = dst;
    c->rport = port;
    c->mss = 536;   /* Lo mínimo seguro hasta que la otra parte diga cuánto. */
    c->rto = RTO_START;

    uint64_t f = net_lock_take();
    c->nif = net_route_locked(dst);
    int slot = -1;
    for (int i = 0; i < MAX_CONNS; i++) {
        if (conns[i] == NULL) { slot = i; break; }
    }
    if (c->nif == NULL || slot < 0) {
        net_lock_release(f);
        *err = c->nif == NULL ? NET_ENONET : NET_ENOMEM;
        kfree(sbuf);
        kfree(rbuf);
        kfree(c);
        return NULL;
    }
    if (c->mss > MSS_LOCAL) c->mss = MSS_LOCAL;
    uint32_t rnd[2];
    do {
        random_bytes(rnd, sizeof(rnd));
        c->lport = (uint16_t)(49152 + rnd[0] % 16384);
    } while (find(dst, port, c->lport) != NULL);
    c->iss = rnd[1];
    c->snd_una = c->snd_nxt = c->iss;
    c->state = TCP_SYN_SENT;
    conns[slot] = c;
    output(c);
    net_lock_release(f);
    *err = 0;
    return c;
}

int tcp_status(struct tcp_conn *c) {
    uint64_t f = net_lock_take();
    int r = 0;
    if (c->state == TCP_SYN_SENT) r |= TCP_ST_CONNECTING;
    if (c->rlen > 0 || c->peer_fin || c->state == TCP_CLOSED) r |= TCP_ST_READABLE;
    if ((c->state == TCP_ESTABLISHED || c->state == TCP_CLOSE_WAIT) && !c->fin_wanted && c->slen < SBUF) {
        r |= TCP_ST_WRITABLE;
    }
    if (c->state == TCP_CLOSED && c->error) r |= TCP_ST_ERROR;
    net_lock_release(f);
    return r;
}

int tcp_error(struct tcp_conn *c) {
    return c->error;
}

void tcp_local(struct tcp_conn *c, ip4_t *ip, uint16_t *port) {
    *ip = c->nif ? c->nif->ip : 0;
    *port = c->lport;
}

int64_t tcp_try_write(struct tcp_conn *c, const void *data, size_t len) {
    uint64_t f = net_lock_take();
    if ((c->state != TCP_ESTABLISHED && c->state != TCP_CLOSE_WAIT) || c->fin_wanted) {
        int e = c->error ? c->error : NET_ECLOSED;
        net_lock_release(f);
        return e;
    }
    uint32_t room = SBUF - c->slen;
    size_t n = len < room ? len : room;
    memcpy(c->sbuf + c->slen, data, n);
    c->slen += (uint32_t)n;
    output(c);
    net_lock_release(f);
    return (int64_t)n;
}

void tcp_shutdown_send(struct tcp_conn *c) {
    uint64_t f = net_lock_take();
    if (c->state == TCP_ESTABLISHED || c->state == TCP_CLOSE_WAIT) {
        c->state = c->state == TCP_ESTABLISHED ? TCP_FIN_WAIT_1 : TCP_LAST_ACK;
        c->fin_wanted = true;
        output(c);
    }
    net_lock_release(f);
}

struct tcp_conn *tcp_connect(ip4_t dst, uint16_t port, uint32_t timeout_ms, int *err) {
    struct tcp_conn *c = tcp_connect_start(dst, port, err);
    if (c == NULL) {
        return NULL;
    }
    uint64_t f;
    uint64_t deadline = timer_ticks() + (uint64_t)timeout_ms * TIMER_HZ / 1000;
    while (c->state == TCP_SYN_SENT && timer_ticks() < deadline) {
        thread_sleep_ms(10);
    }
    if (c->state == TCP_SYN_SENT || c->state == TCP_CLOSED) {
        *err = c->error ? c->error : NET_ETIMEOUT;
        f = net_lock_take();
        finish(c, *err);
        c->orphan = true;
        net_lock_release(f);
        return NULL;
    }
    *err = 0;
    return c;
}

int64_t tcp_write(struct tcp_conn *c, const void *data, size_t len) {
    const uint8_t *p = data;
    size_t done = 0;
    while (done < len) {
        int64_t n = tcp_try_write(c, p + done, len - done);
        if (n < 0) return n;
        done += (size_t)n;
        if (done < len) thread_sleep_ms(10);   /* Búfer lleno: esperar confirmaciones. */
    }
    return (int64_t)len;
}

int64_t tcp_read(struct tcp_conn *c, void *buf, size_t len, uint32_t timeout_ms) {
    uint64_t deadline = timer_ticks() + (uint64_t)timeout_ms * TIMER_HZ / 1000;
    for (;;) {
        uint64_t f = net_lock_take();
        if (c->rlen > 0) {
            size_t n = len < c->rlen ? len : c->rlen;
            uint8_t *out = buf;
            for (size_t i = 0; i < n; i++) out[i] = c->rbuf[(c->rhead + i) % RBUF];
            c->rhead = (c->rhead + (uint32_t)n) % RBUF;
            c->rlen -= (uint32_t)n;
            /* Si la ventana se había achicado mucho, avisar que hay lugar. */
            if (c->last_wnd < RBUF / 4 && free_window(c) >= RBUF / 2 && c->state != TCP_CLOSED) {
                c->ack_now = true;
                output(c);
            }
            net_lock_release(f);
            return (int64_t)n;
        }
        bool eof = c->peer_fin;
        int e = c->state == TCP_CLOSED && !eof ? (c->error ? c->error : NET_ECLOSED) : 0;
        net_lock_release(f);
        if (eof) return 0;
        if (e) return e;
        if (timer_ticks() >= deadline) return NET_ETIMEOUT;
        thread_sleep_ms(10);
    }
}

void tcp_close(struct tcp_conn *c) {
    uint64_t f = net_lock_take();
    c->orphan = true;
    c->timer_at = timer_ticks() + ORPHAN_TICKS;
    if (c->rlen > 0 && c->state != TCP_CLOSED && c->state != TCP_SYN_SENT) {
        /* Se cierra sin leer todo: se corta de una vez (como hace Linux). */
        send_segment(c, c->snd_nxt, F_RST | F_ACK, NULL, 0);
        finish(c, 0);
    } else if (c->state == TCP_ESTABLISHED || c->state == TCP_CLOSE_WAIT) {
        c->state = c->state == TCP_ESTABLISHED ? TCP_FIN_WAIT_1 : TCP_LAST_ACK;
        c->fin_wanted = true;
        output(c);
    } else if (c->state == TCP_SYN_SENT) {
        finish(c, 0);
    }
    net_lock_release(f);
}

void net_cmd_tcp(void) {
    uint64_t f = net_lock_take();
    int n = 0;
    for (int i = 0; i < MAX_CONNS; i++) {
        struct tcp_conn *c = conns[i];
        if (c == NULL) continue;
        char a[16];
        net_format_ip(c->remote, a);
        kprintf("  TCP %u -> %s:%u, %s\n", c->lport, a, c->rport, state_names[c->state]);
        n++;
    }
    net_lock_release(f);
    if (n == 0) kprintf("  No hay conexiones TCP abiertas.\n");
}
