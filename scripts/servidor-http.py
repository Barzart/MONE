#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Servidor web de prueba para MONE. QEMU lo lanza por cada conexión
(-netdev user,guestfwd=tcp:10.0.2.100:80-cmd:...): la petición llega por la
entrada estándar y la respuesta sale por la salida estándar.

  /hola.txt    texto corto con acentos
  /grande.bin  1 MiB de bytes conocidos (ver --suma)
  /mover       redirige (301) a /hola.txt
  /trozos      texto en trozos (Transfer-Encoding: chunked)
  /corto       promete 100 bytes y manda 10 (descarga cortada)
  otro         404
"""
import sys
import zlib


def grande():
    return bytes((i * 7 + (i >> 9)) & 0xFF for i in range(1024 * 1024))


if __name__ == "__main__" and len(sys.argv) > 1 and sys.argv[1] == "--suma":
    print("%08x" % zlib.crc32(grande()))
    sys.exit(0)

def responder(entrada, salida, esquema="http", servidor="10.0.2.100"):
    """Lee la petición de entrada (un archivo binario) y escribe la respuesta."""
    linea = entrada.readline().decode("latin-1").split()
    while entrada.readline() not in (b"\r\n", b"\n", b""):
        pass
    ruta = linea[1] if len(linea) > 1 else "/"
    extra = b""
    if ruta == "/hola.txt":
        estado, cuerpo = b"200 OK", "Hola desde el servidor de prueba. Ñandú y camarón.\n".encode()
    elif ruta == "/grande.bin":
        estado, cuerpo = b"200 OK", grande()
    elif ruta == "/trozos":
        # En trozos (chunked), aunque se pidió HTTP/1.0: el cliente debe entenderlos.
        cuerpo = "Hola en trozos. Ñandú.\n".encode()
        salida.write(b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n")
        for i in range(0, len(cuerpo), 5):
            t = cuerpo[i:i + 5]
            salida.write(b"%x;x=1\r\n%s\r\n" % (len(t), t))
        salida.write(b"0\r\nX-Final: si\r\n\r\n")
        salida.flush()
        return
    elif ruta == "/corto":
        # Promete 100 bytes y manda 10: el cliente no debe darlo por bueno.
        salida.write(b"HTTP/1.0 200 OK\r\nContent-Length: 100\r\n\r\n0123456789")
        salida.flush()
        return
    elif ruta == "/mover":
        estado, cuerpo = b"301 Moved Permanently", b""
        extra = ("Location: %s://%s/hola.txt\r\n" % (esquema, servidor)).encode()
    else:
        estado, cuerpo = b"404 Not Found", b"no existe\n"
    salida.write(b"HTTP/1.0 " + estado + b"\r\nContent-Length: " + str(len(cuerpo)).encode() + b"\r\n" + extra + b"\r\n")
    salida.write(cuerpo)
    salida.flush()


if __name__ == "__main__":
    responder(sys.stdin.buffer, sys.stdout.buffer)
