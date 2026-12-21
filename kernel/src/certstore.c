/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Lista de autoridades de confianza: los archivos .der de
 * /sistema/certificados (cada uno con uno o varios certificados seguidos).
 * /sistema es de solo lectura mientras MONE funciona, así que ningún
 * programa puede agregar una autoridad falsa para espiar conexiones
 * seguras. La lista se lee una vez, la primera vez que hace falta. */
#include "certstore.h"
#include "heap.h"
#include "net.h"
#include "tls.h"
#include "rtc.h"
#include "sched.h"
#include "spinlock.h"
#include "users.h"
#include "vfs.h"

#define MAX_ROOTS 400
#define MAX_FILES 16

static struct spinlock lock;
static int state;                 /* 0 sin leer, 1 leyendo, 2 lista. */
static struct x509_cert *roots;
static int root_count;

struct names {
    char name[MAX_FILES][VFS_NAME_MAX];
    int count;
};

static bool visit(const struct vfs_entry *e, void *ctx) {
    struct names *n = ctx;
    size_t len = 0;
    while (e->name[len]) len++;
    if (!e->is_dir && len > 4 && n->count < MAX_FILES && e->name[len - 4] == '.'
        && (e->name[len - 3] | 32) == 'd' && (e->name[len - 2] | 32) == 'e' && (e->name[len - 1] | 32) == 'r') {
        for (size_t i = 0; i <= len; i++) n->name[n->count][i] = e->name[i];
        n->count++;
    }
    return true;
}

static void load(void) {
    roots = kzalloc(sizeof(struct x509_cert) * MAX_ROOTS);
    struct names *names = kzalloc(sizeof(*names));
    if (roots == NULL || names == NULL) {
        kfree(names);
        return;
    }
    users_system_begin();
    vfs_list(CERTS_DIR, visit, names);
    for (int f = 0; f < names->count; f++) {
        char path[sizeof(CERTS_DIR) + VFS_NAME_MAX + 1];
        size_t p = 0;
        for (const char *s = CERTS_DIR "/"; *s; s++) path[p++] = *s;
        for (const char *s = names->name[f]; *s && p + 1 < sizeof(path); s++) path[p++] = *s;
        path[p] = '\0';
        void *data;
        size_t size;
        if (!vfs_read_all(path, &data, &size)) continue;
        /* Los datos se quedan en memoria: los certificados apuntan a ellos. */
        struct der in = { data, size };
        while (in.len > 0 && root_count < MAX_ROOTS) {
            const uint8_t *start = in.p;
            struct der body;
            if (!der_get(&in, 0x30, &body)) break;
            if (x509_parse(start, (size_t)(in.p - start), &roots[root_count])) root_count++;
        }
    }
    users_system_end();
    kfree(names);
}

int certs_roots(const struct x509_cert **out) {
    for (;;) {
        uint64_t f = spin_lock(&lock);
        if (state == 2) {
            spin_unlock(&lock, f);
            break;
        }
        if (state == 0) {
            state = 1;
            spin_unlock(&lock, f);
            load();
            f = spin_lock(&lock);
            state = 2;
            spin_unlock(&lock, f);
            break;
        }
        spin_unlock(&lock, f);
        thread_sleep_ms(10);   /* Otro hilo la está leyendo. */
    }
    *out = roots;
    return root_count;
}

uint64_t certs_now(void) {
    struct rtc_time t;
    if (!rtc_read(&t)) return 0;
    return (uint64_t)t.year * 10000000000ull + (uint64_t)t.month * 100000000ull + (uint64_t)t.day * 1000000ull
         + (uint64_t)t.hour * 10000ull + (uint64_t)t.minute * 100ull + t.second;
}

/* ---- TLS sobre TCP ---- */

struct tcp_io {
    struct tcp_conn *c;
    void (*lock)(void *);
    void (*unlock)(void *);
    void *lock_ctx;
};

static int64_t io_read(void *ctx, void *buf, size_t len, uint32_t timeout_ms) {
    struct tcp_io *io = ctx;
    int64_t n = tcp_read(io->c, buf, len, timeout_ms);
    if (n == NET_ETIMEOUT) return TLS_ETIMEOUT;
    return n < 0 ? TLS_EIO : n;
}

static int64_t io_write(void *ctx, const void *buf, size_t len) {
    struct tcp_io *io = ctx;
    return tcp_write(io->c, buf, len);
}

static void io_lock(void *ctx) {
    struct tcp_io *io = ctx;
    if (io->lock != NULL) io->lock(io->lock_ctx);
}

static void io_unlock(void *ctx) {
    struct tcp_io *io = ctx;
    if (io->unlock != NULL) io->unlock(io->lock_ctx);
}

/* El contexto vive mientras viva la conexión TLS: va pegado a ella en el heap. */
struct tls *tls_over_tcp(struct tcp_conn *c, const char *host, void (*lock)(void *), void (*unlock)(void *),
                         void *lock_ctx, int *err, int *cert_err) {
    struct tcp_io *ctx = kzalloc(sizeof(*ctx));
    if (ctx == NULL) {
        *err = TLS_ENOMEM;
        *cert_err = 0;
        return NULL;
    }
    ctx->c = c;
    ctx->lock = lock;
    ctx->unlock = unlock;
    ctx->lock_ctx = lock_ctx;
    const struct x509_cert *roots;
    int n = certs_roots(&roots);
    struct tls_io io = { ctx, io_read, io_write, io_lock, io_unlock };
    struct tls *t = tls_connect(&io, host, certs_now(), roots, n, err, cert_err);
    if (t == NULL) kfree(ctx);
    return t;
}

void tls_over_tcp_close(struct tls *t) {
    if (t == NULL) return;
    void *ctx = tls_io_ctx(t);
    tls_close(t);
    kfree(ctx);
}
