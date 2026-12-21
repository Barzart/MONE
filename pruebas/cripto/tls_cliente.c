/* SPDX-License-Identifier: GPL-2.0-or-later */
/* tls_cliente <raices.der> <puerto> <sitio> <AAAAMMDDhhmmss> <ruta>:
 * se conecta con el TLS de MONE a 127.0.0.1:<puerto> (servidor-https.py
 * --puerto) y pide la ruta. Escribe "OK <cifrado> <bytes>" o "ERROR <n> <certificado>". */
#include <poll.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include "comun.h"
#include "tls.h"

static int64_t leer(void *ctx, void *buf, size_t len, uint32_t ms) {
    int fd = *(int *)ctx;
    struct pollfd p = { fd, POLLIN, 0 };
    if (poll(&p, 1, (int)ms) <= 0) return TLS_ETIMEOUT;
    ssize_t r = recv(fd, buf, len, 0);
    return r < 0 ? -1 : r;
}

static int64_t escribir(void *ctx, const void *buf, size_t len) {
    return send(*(int *)ctx, buf, len, MSG_NOSIGNAL) == (ssize_t)len ? (int64_t)len : -1;
}

static struct x509_cert raices[400];

int main(int argc, char **argv) {
    if (argc != 6) return 2;
    size_t rn;
    uint8_t *r = leer_archivo(argv[1], &rn);
    int nr = 0;
    struct der in = { r, rn };
    while (in.len > 0 && nr < 400) {
        const uint8_t *s = in.p;
        struct der x;
        if (!der_get(&in, 0x30, &x)) break;
        if (x509_parse(s, (size_t)(in.p - s), &raices[nr])) nr++;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)atoi(argv[2]));
    a.sin_addr.s_addr = htonl(0x7f000001);
    for (int i = 0; connect(fd, (struct sockaddr *)&a, sizeof(a)) != 0; i++) {
        if (i == 50) { perror("connect"); return 2; }
        usleep(100000);
        close(fd);
        fd = socket(AF_INET, SOCK_STREAM, 0);
    }
    struct tls_io io = { &fd, leer, escribir };
    int err, cert_err;
    struct tls *t = tls_connect(&io, argv[3], strtoull(argv[4], NULL, 10), raices, nr, &err, &cert_err);
    if (t == NULL) {
        printf("ERROR %d %d\n", err, cert_err);
        return 0;
    }
    char req[300];
    int n = snprintf(req, sizeof(req), "GET %s HTTP/1.0\r\nHost: x\r\n\r\n", argv[5]);
    tls_write(t, req, (size_t)n);
    static char buf[70000];
    long total = 0;
    int64_t k;
    while ((k = tls_read(t, buf, sizeof(buf), 15000)) > 0) total += k;
    printf("%s %s %ld\n", k == 0 ? "OK" : "CORTADO", tls_cipher_name(t), total);
    tls_close(t);
    close(fd);
    return 0;
}
