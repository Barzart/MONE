#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Servidor HTTPS de prueba para MONE. Como servidor-http.py, QEMU lo lanza
por cada conexión (guestfwd=...-cmd:...) y la conexión es la entrada y la
salida estándar; aquí además va cifrada con TLS (Python ssl).

  servidor-https.py <certificados.pem> <clave.key> [--aes] [--tls12] [--puerto N]

  --aes     solo TLS_AES_128_GCM_SHA256 (para probar AES-GCM en MONE)
  --tls12   solo TLS 1.2 (MONE debe negarse)
  --puerto  escuchar en 127.0.0.1:N en vez de usar la entrada estándar
            (para probar el código TLS fuera de QEMU)"""
import importlib.util
import io
import os
import socket
import sys
import tempfile

args = sys.argv[1:]
aes = "--aes" in args
tls12 = "--tls12" in args
puerto = None
if "--puerto" in args:
    puerto = int(args[args.index("--puerto") + 1])
cert, clave = args[0], args[1]

if aes:
    # TLS 1.3 no deja elegir el cifrado desde Python: se hace con la
    # configuración de OpenSSL, antes de cargar ssl.
    conf = tempfile.NamedTemporaryFile("w", suffix=".cnf", delete=False)
    conf.write("openssl_conf = c\n[c]\nssl_conf = s\n[s]\nsystem_default = d\n"
               "[d]\nCiphersuites = TLS_AES_128_GCM_SHA256\n")
    conf.close()
    os.environ["OPENSSL_CONF"] = conf.name

import ssl  # noqa: E402

aqui = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("servidor_http", os.path.join(aqui, "servidor-http.py"))
http = importlib.util.module_from_spec(spec)
spec.loader.exec_module(http)

ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.load_cert_chain(cert, clave)
if tls12:
    ctx.maximum_version = ssl.TLSVersion.TLSv1_2
else:
    ctx.minimum_version = ssl.TLSVersion.TLSv1_3
ctx.num_tickets = 1   # Un NewSessionTicket: MONE debe saber ignorarlo.


class Cable:
    """La conexión de abajo: un socket o la entrada/salida estándar."""

    def __init__(self, sock=None):
        self.sock = sock

    def leer(self):
        if self.sock:
            return self.sock.recv(65536)
        return os.read(0, 65536)

    def escribir(self, datos):
        if self.sock:
            self.sock.sendall(datos)
        else:
            while datos:
                n = os.write(1, datos)
                datos = datos[n:]


def atender(cable):
    entrada, salida = ssl.MemoryBIO(), ssl.MemoryBIO()
    tls = ctx.wrap_bio(entrada, salida, server_side=True)

    def vaciar():
        datos = salida.read()
        if datos:
            cable.escribir(datos)

    def esperar(funcion, *a):
        while True:
            try:
                r = funcion(*a)
                vaciar()
                return r
            except ssl.SSLWantReadError:
                vaciar()
                datos = cable.leer()
                if not datos:
                    raise EOFError
                entrada.write(datos)

    try:
        esperar(tls.do_handshake)
        peticion = b""
        while b"\r\n\r\n" not in peticion:
            peticion += esperar(tls.read, 65536)
        respuesta = io.BytesIO()
        http.responder(io.BytesIO(peticion), respuesta, "https", "10.0.2.101")
        datos = respuesta.getvalue()
        for i in range(0, len(datos), 16384):
            esperar(tls.write, datos[i:i + 16384])
        try:
            tls.unwrap()   # close_notify
        except ssl.SSLWantReadError:
            pass
        vaciar()
    except (EOFError, ssl.SSLError, ConnectionError) as e:
        try:
            vaciar()   # El aviso de error de TLS, si lo hay.
        except OSError:
            pass
        print("servidor-https:", e, file=sys.stderr)


if puerto is None:
    atender(Cable())
else:
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", puerto))
    s.listen(5)
    while True:
        c, _ = s.accept()
        atender(Cable(c))
        c.close()
