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
 * una cuenta de usos, y se libera cuando nadie lo está usando. */
#include "netsock.h"
#include "heap.h"
#include "monenet.h"
#include "net.h"
#include "nt.h"
#include "process.h"
#include "sched.h"
#include "spinlock.h"
#include "timer.h"
#include "usercopy.h"

#define CHUNK 16384

struct ksock {
    struct tcp_conn *conn;   /* NULL hasta connect. */
    int refs;                /* La tabla + cada llamada en curso. */
};

static struct spinlock sock_lock;

static bool interrupted(void) {
    struct thread *t = thread_current();
    return t->kill_pending || (t->process != NULL && t->process->terminating);
}

static void put(struct ksock *s) {
    uint64_t f = spin_lock(&sock_lock);
    bool last = --s->refs == 0;
    spin_unlock(&sock_lock, f);
    if (last) {
        if (s->conn != NULL) tcp_close(s->conn);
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
    if (r->type != 1) return MNET_EPROTO;
    struct ksock *s = kzalloc(sizeof(*s));
    if (s == NULL) return MNET_ENOMEM;
    s->refs = 1;
    uint64_t f = spin_lock(&sock_lock);
    for (uint32_t i = 0; i < MNET_MAX_SOCKETS; i++) {
        if (p->sockets[i] == NULL) {
            p->sockets[i] = s;
            spin_unlock(&sock_lock, f);
            return (int32_t)(i + 1);
        }
    }
    spin_unlock(&sock_lock, f);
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
    if (st & TCP_ST_WRITABLE) r |= MNET_POLL_WRITE;
    if (st & TCP_ST_ERROR) r |= MNET_POLL_ERROR;
    return r;
}

ntstatus net_socket_call(uint32_t code, uint64_t args) {
    struct process *p = process_current();
    if (p == NULL) return (ntstatus)MNET_EINVAL;
    struct mnet_req r;
    if (!copy_from_user(&r, args, sizeof(r))) return (ntstatus)MNET_EFAULT;
    if (p->isolated) {
        return (ntstatus)MNET_EDENIED;   /* Las apps aisladas no salen a internet. */
    }
    int32_t result;
    switch (code) {
    case MNET_SOCKET:
        return (ntstatus)do_socket(p, &r);
    case MNET_CLOSE:
        return (ntstatus)do_close(p, r.id);
    case MNET_RESOLVE:
        result = do_resolve(&r);
        if (result == 0 && !copy_to_user(args, &r, sizeof(r))) result = MNET_EFAULT;
        return (ntstatus)result;
    default:
        break;
    }
    struct ksock *s = get(p, r.id);
    if (s == NULL) return (ntstatus)MNET_EBADF;
    switch (code) {
    case MNET_CONNECT:  result = do_connect(s, &r); break;
    case MNET_SEND:     result = do_send(s, &r); break;
    case MNET_RECV:     result = do_recv(s, &r); break;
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
