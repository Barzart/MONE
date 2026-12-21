/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Red para los programas: lo que se dicen el kernel de MONE y la ws2_32.dll
 * (Winsock) de MONE. Igual que las ventanas (moneui.h): una llamada "unix"
 * de Wine (syscall 0x7f00) con el código en rdx y un struct mnet_req * en
 * r8. Lo usan los dos lados: solo tipos de tamaño fijo.
 *
 * TCP de salida (connect, send, recv), UDP (sendto, recvfrom), DNS y TLS
 * (HTTPS): el kernel cifra una conexión TCP y revisa el certificado. */
#ifndef MONE_MONENET_H
#define MONE_MONENET_H

#include <stdint.h>

#define MNET_SOCKET   0x4e00 /* -> id del socket (1..MNET_MAX_SOCKETS) */
#define MNET_CONNECT  0x4e01 /* id, ip, port, timeout_ms */
#define MNET_SEND     0x4e02 /* id, buf, len, flags -> bytes */
#define MNET_RECV     0x4e03 /* id, buf, len, timeout_ms, flags -> bytes (0 = terminó) */
#define MNET_CLOSE    0x4e04 /* id */
#define MNET_SHUTDOWN 0x4e05 /* id: no mandar más */
#define MNET_RESOLVE  0x4e06 /* buf = nombre (ASCII), len -> ip */
#define MNET_POLL     0x4e07 /* id -> MNET_POLL_* */
#define MNET_INFO     0x4e08 /* id -> local_ip, local_port, ip, port */
#define MNET_SENDTO   0x4e09 /* UDP: id, ip, port, buf, len, flags -> bytes */
#define MNET_RECVFROM 0x4e0a /* UDP: id, buf, len, timeout_ms, flags -> bytes; ip, port y len (tamaño real) */
#define MNET_TLS      0x4e0b /* TCP ya conectado: id, buf = nombre del servidor, len -> 0.
                              * Desde ahí send y recv van cifrados (TLS 1.3). Si el
                              * certificado no sirve: MNET_ECERT y flags = MNET_CERT_*. */
#define MNET_FIRST    MNET_SOCKET
#define MNET_LAST     MNET_TLS

#define MNET_UDP_MAX     1472 /* Datos por datagrama (sin fragmentar). */

#define MNET_MAX_SOCKETS 32  /* Por programa. */
#define MNET_FOREVER     0xffffffffu
#define MNET_NONBLOCK    1   /* flags: no esperar. */

#define MNET_POLL_READ    1
#define MNET_POLL_WRITE   2
#define MNET_POLL_ERROR   4
#define MNET_POLL_PENDING 8  /* Todavía conectando. */

/* Errores (el resultado se lee como int32_t). Los primeros son los de la
 * pila de red del kernel (net.h). */
#define MNET_ENONET     (-1)
#define MNET_ENOTFOUND  (-2)
#define MNET_ETIMEOUT   (-3)
#define MNET_EBADNAME   (-4)
#define MNET_EREFUSED   (-5)
#define MNET_ERESET     (-6)
#define MNET_ENOMEM     (-7)
#define MNET_ECLOSED    (-8)
#define MNET_EBADF      (-20)
#define MNET_EWOULDBLOCK (-21)
#define MNET_EINVAL     (-22)
#define MNET_EDENIED    (-23) /* App aislada o bloqueada en el cortafuegos: sin red. */
#define MNET_ENOTCONN   (-24)
#define MNET_EISCONN    (-25)
#define MNET_ETOOMANY   (-26)
#define MNET_EPROTO     (-27) /* Tipo de socket que MONE aún no tiene. */
#define MNET_EINTR      (-28)
#define MNET_EFAULT     (-29)
#define MNET_EMSGSIZE   (-30) /* Datagrama demasiado grande (o cortado al recibir). */
#define MNET_ETLS       (-31) /* La conexión segura falló (el servidor no habla bien TLS). */
#define MNET_ECERT      (-32) /* El certificado del servidor no sirve (flags dice por qué). */
#define MNET_ETLSOLD    (-33) /* El servidor no habla TLS 1.3. */

/* Por qué no sirve el certificado (MNET_ECERT). */
#define MNET_CERT_BAD        1 /* Mal formado. */
#define MNET_CERT_EXPIRED    2
#define MNET_CERT_NOTYET     3 /* Todavía no vale (o el reloj está mal). */
#define MNET_CERT_NAME       4 /* Es de otro sitio. */
#define MNET_CERT_UNTRUSTED  5 /* No lo firmó una autoridad de confianza. */
#define MNET_CERT_WEAK       6 /* Firma insegura o desconocida. */
#define MNET_CERT_CONSTRAINT 7 /* Firmado por quien no tenía permiso. */
#define MNET_CERT_NOROOTS    8 /* MONE no tiene la lista de autoridades. */

struct mnet_req {
    uint32_t id;
    uint32_t ip;              /* IPv4 en orden "humano": 10.0.2.2 = 0x0a000202. */
    uint16_t port;
    uint16_t type;            /* MNET_SOCKET: 1 = TCP (SOCK_STREAM), 2 = UDP. */
    uint32_t timeout_ms;
    uint32_t flags;
    uint32_t len;
    uint64_t buf;
    uint32_t local_ip;
    uint16_t local_port;
    uint16_t reserved;
};

#endif
