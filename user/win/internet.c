/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Un programa de Windows que usa internet con Winsock (ws2_32.dll), como lo
 * haría cualquier programa: getaddrinfo, socket, connect, send, recv,
 * select y closesocket. Descarga una página por HTTP y la muestra.
 *
 *   internet.exe [servidor] [ruta]   (por omisión 10.0.2.100 /hola.txt) */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    const char *host = argc > 1 ? argv[1] : "10.0.2.100";
    const char *path = argc > 2 ? argv[2] : "/hola.txt";
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        printf("Internet: WSAStartup fallo\n");
        return 1;
    }
    printf("Winsock: %s\n", wsa.szDescription);

    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    int e = getaddrinfo(host, "http", &hints, &res);
    if (e != 0) {
        printf("Internet: no se encontro %s (error %d)\n", host, e);
        return 2;
    }
    char ip[16];
    inet_ntop(AF_INET, &((struct sockaddr_in *)res->ai_addr)->sin_addr, ip, sizeof(ip));
    printf("%s es %s\n", host, ip);

    SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == INVALID_SOCKET) {
        int err = WSAGetLastError();
        printf("Internet: no se pudo crear el socket (error %d%s)\n", err,
               err == WSAEACCES ? ": sin permiso de red" : "");
        freeaddrinfo(res);
        return err == WSAEACCES ? 9 : 3;
    }
    if (connect(s, res->ai_addr, (int)res->ai_addrlen) == SOCKET_ERROR) {
        printf("Internet: no se pudo conectar (error %d)\n", WSAGetLastError());
        freeaddrinfo(res);
        return 4;
    }
    freeaddrinfo(res);

    char req[512];
    int n = snprintf(req, sizeof(req), "GET %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", path, host);
    if (send(s, req, n, 0) != n) {
        printf("Internet: send fallo (error %d)\n", WSAGetLastError());
        return 5;
    }

    /* Esperar con select a que llegue algo (como hacen muchos programas). */
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(s, &rd);
    struct timeval tv = { 10, 0 };
    if (select(0, &rd, NULL, NULL, &tv) != 1 || !FD_ISSET(s, &rd)) {
        printf("Internet: select no aviso que habia datos\n");
        return 6;
    }

    static char resp[65536];
    int total = 0;
    for (;;) {
        int r = recv(s, resp + total, (int)sizeof(resp) - 1 - total, 0);
        if (r == 0) break;
        if (r < 0) {
            printf("Internet: recv fallo (error %d)\n", WSAGetLastError());
            return 7;
        }
        total += r;
        if (total >= (int)sizeof(resp) - 1) break;
    }
    resp[total] = '\0';
    closesocket(s);
    WSACleanup();

    char *body = strstr(resp, "\r\n\r\n");
    if (strncmp(resp, "HTTP/1.", 7) != 0 || body == NULL) {
        printf("Internet: respuesta rara (%d bytes)\n", total);
        return 8;
    }
    printf("Recibido (%d bytes): %s", total, body + 4);
    printf("Internet: todo correcto\n");
    return 0;
}
