/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Un programa de Windows que usa UDP con Winsock (ws2_32.dll): sendto,
 * recvfrom, select, connect y getsockname, contra un eco UDP
 * (scripts/eco-udp.py).
 *
 *   udp.exe [servidor] [puerto]   (por omisión 10.0.2.2 20780)
 *
 * Termina con 0 si todo salió bien y con 9 si no tiene permiso de red (app
 * aislada o bloqueada en el cortafuegos). */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int esperar(SOCKET s, int segundos) {
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(s, &rd);
    struct timeval tv = { segundos, 0 };
    return select(0, &rd, NULL, NULL, &tv) == 1 && FD_ISSET(s, &rd);
}

int main(int argc, char **argv) {
    const char *host = argc > 1 ? argv[1] : "10.0.2.2";
    int port = argc > 2 ? atoi(argv[2]) : 20780;
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        int err = WSAGetLastError();
        printf("UDP: no se pudo crear el socket (error %d%s)\n", err,
               err == WSAEACCES ? ": sin permiso de red" : "");
        return err == WSAEACCES ? 9 : 2;
    }
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons((u_short)port);
    inet_pton(AF_INET, host, &to.sin_addr);

    /* 1. sendto / recvfrom, con un mensaje corto y uno grande. */
    static char msg[1400], resp[2048];
    for (int vuelta = 0; vuelta < 2; vuelta++) {
        int len = vuelta == 0 ? 12 : (int)sizeof(msg);
        for (int i = 0; i < len; i++) msg[i] = (char)('a' + (i * 7 + vuelta) % 26);
        memcpy(msg, "hola UDP", 8);
        if (sendto(s, msg, len, 0, (struct sockaddr *)&to, sizeof(to)) != len) {
            int err = WSAGetLastError();
            printf("UDP: sendto fallo (error %d)\n", err);
            return err == WSAEACCES ? 9 : 3;
        }
        if (!esperar(s, 5)) {
            printf("UDP: no llego el eco\n");
            return 4;
        }
        struct sockaddr_in from;
        int fromlen = sizeof(from);
        int n = recvfrom(s, resp, sizeof(resp), 0, (struct sockaddr *)&from, &fromlen);
        if (n != len || memcmp(resp, msg, len) != 0) {
            printf("UDP: el eco llego mal (%d bytes, error %d)\n", n, WSAGetLastError());
            return 5;
        }
        if (from.sin_addr.s_addr != to.sin_addr.s_addr || from.sin_port != to.sin_port) {
            printf("UDP: recvfrom dio otra direccion\n");
            return 5;
        }
        printf("UDP: eco de %d bytes correcto\n", n);
    }

    /* 2. Nuestro puerto: al azar y alto. */
    struct sockaddr_in yo;
    int yolen = sizeof(yo);
    if (getsockname(s, (struct sockaddr *)&yo, &yolen) != 0 || ntohs(yo.sin_port) < 49152) {
        printf("UDP: getsockname dio un puerto raro (%u)\n", ntohs(yo.sin_port));
        return 6;
    }

    /* 3. Un datagrama demasiado grande se rechaza. */
    static char enorme[3000];
    if (sendto(s, enorme, sizeof(enorme), 0, (struct sockaddr *)&to, sizeof(to)) != SOCKET_ERROR
     || WSAGetLastError() != WSAEMSGSIZE) {
        printf("UDP: se acepto un datagrama de 3000 bytes\n");
        return 7;
    }

    /* 4. Con connect(): send/recv, y lo que manda otro puerto no entra. */
    if (connect(s, (struct sockaddr *)&to, sizeof(to)) != 0) {
        printf("UDP: connect fallo (error %d)\n", WSAGetLastError());
        return 8;
    }
    const char *c = "conectado: hola";
    if (send(s, c, (int)strlen(c), 0) != (int)strlen(c)) {
        printf("UDP: send fallo (error %d)\n", WSAGetLastError());
        return 8;
    }
    DWORD ms = 5000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&ms, sizeof(ms));
    int n = recv(s, resp, sizeof(resp) - 1, 0);
    if (n < 0) {
        printf("UDP: recv fallo (error %d)\n", WSAGetLastError());
        return 8;
    }
    resp[n] = '\0';
    if (strcmp(resp, c) != 0) {
        printf("UDP: con connect llego '%s'\n", resp);
        return 8;
    }
    /* Nada más esperando (el "intruso" se descartó). */
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    if (recv(s, resp, sizeof(resp), 0) != SOCKET_ERROR || WSAGetLastError() != WSAEWOULDBLOCK) {
        printf("UDP: entro un datagrama de otro puerto\n");
        return 8;
    }
    closesocket(s);
    WSACleanup();
    printf("UDP: todo correcto\n");
    return 0;
}
