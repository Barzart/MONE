#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Eco UDP para las pruebas (scripts/test-boot.sh): devuelve cada datagrama a
# quien lo mandó. QEMU (red "user") lleva lo que MONE manda a 10.0.2.2 a
# este programa en 127.0.0.1.
#
# Si el mensaje empieza con "conectado", antes de contestar manda
# "intruso" desde otro puerto: un socket UDP con connect() no debe verlo.
import socket
import sys

puerto = int(sys.argv[1]) if len(sys.argv) > 1 else 20780
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind(("127.0.0.1", puerto))
otro = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
otro.bind(("127.0.0.1", 0))
while True:
    datos, quien = s.recvfrom(65535)
    if datos.startswith(b"conectado"):
        otro.sendto(b"intruso", quien)
    s.sendto(datos, quien)
