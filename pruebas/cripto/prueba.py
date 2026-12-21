#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Pruebas del cifrado de MONE (kernel/src: sha512, aead, x25519, pk, x509,
tls) fuera de MONE, en Linux: se compila el mismo código del kernel con gcc
y AddressSanitizer, y se compara con la biblioteca cryptography de Python.

  python3 pruebas/cripto/prueba.py [carpeta de trabajo]

Sale con 0 si todo está bien. Lo corre "make prueba-cripto" (y la CI)."""
import datetime
import os
import subprocess
import sys
import time

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec, padding, rsa, utils
from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey
from cryptography.hazmat.primitives.ciphers.aead import AESGCM, ChaCha20Poly1305
import hashlib

aqui = os.path.dirname(os.path.abspath(__file__))
raiz = os.path.normpath(os.path.join(aqui, "..", ".."))
src = os.path.join(raiz, "kernel", "src")
trabajo = sys.argv[1] if len(sys.argv) > 1 else os.path.join(raiz, "build", "prueba-cripto")
os.makedirs(trabajo, exist_ok=True)
fallos = []


def revisar(nombre, bien, detalle=""):
    print(("bien  " if bien else "MAL   ") + nombre + ("" if bien else "  " + detalle))
    if not bien:
        fallos.append(nombre)


def compilar(programa, fuentes):
    salida = os.path.join(trabajo, programa)
    cmd = ["gcc", "-O1", "-g", "-Wall", "-Wextra", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
           "-I", src, os.path.join(aqui, programa + ".c")] + [os.path.join(src, f + ".c") for f in fuentes] + ["-o", salida]
    subprocess.run(cmd, check=True)
    return salida


def correr(*args, entrada=None):
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0")
    r = subprocess.run(list(args), input=entrada, capture_output=True, text=True, env=env)
    if r.returncode != 0:
        print(r.stderr[-3000:])
        raise SystemExit("%s terminó con %d" % (args[0], r.returncode))
    return r.stdout


# 1. Vectores: SHA-384/512, AEAD y X25519.
p = compilar("vectores", ["crypto", "sha512", "aead", "x25519"])
salida = dict(l.split(" ", 1) for l in correr(p).splitlines())
k, n = bytes(range(32)), bytes(0x40 + i for i in range(12))
aad, pt = bytes(0x80 + i for i in range(20)), bytes((i * 3) & 255 for i in range(300))
cc = ChaCha20Poly1305(k).encrypt(n, pt, aad)
gcm = AESGCM(k[:16]).encrypt(n, pt, aad)
p1 = X25519PrivateKey.from_private_bytes(bytes(i + 1 for i in range(32)))
p2 = X25519PrivateKey.from_private_bytes(bytes(200 - i for i in range(32)))
esperado = {
    "sha384": hashlib.sha384(b"abc").hexdigest(),
    "sha512": hashlib.sha512(bytes((i * 7) & 255 for i in range(1000))).hexdigest(),
    "cc_ct": cc[:-16].hex(), "cc_tag": cc[-16:].hex(), "cc_abre": "1", "cc_alterado": "0",
    "gcm_ct": gcm[:-16].hex(), "gcm_tag": gcm[-16:].hex(), "gcm_abre": "1", "gcm_alterado": "0",
    "x_pub": p1.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw).hex(),
    "x_secreto": p1.exchange(p2.public_key()).hex(),
}
for clave, valor in esperado.items():
    revisar("vector " + clave, salida.get(clave) == valor)

# 2. Firmas RSA (PKCS #1 y PSS) y ECDSA, buenas y alteradas.
p = compilar("firmas", ["crypto", "sha512", "pk"])
H = {256: hashes.SHA256(), 384: hashes.SHA384(), 512: hashes.SHA512()}
lineas, esperado = [], []


def b(x):
    return x.to_bytes((x.bit_length() + 7) // 8, "big").hex()


for bits in (2048, 3072, 4096):
    clave = rsa.generate_private_key(public_exponent=65537, key_size=bits)
    pn = clave.public_key().public_numbers()
    for h in (256, 384, 512):
        for sal in (H[h].digest_size, 0, 20):
            f = clave.sign(b"mensaje", padding.PSS(mgf=padding.MGF1(H[h]), salt_length=sal), H[h])
            lineas.append("pss %d %s %s %s" % (h, b(pn.n), b(pn.e), f.hex()))
            esperado.append(1)
        f = clave.sign(b"mensaje", padding.PKCS1v15(), H[h])
        lineas.append("pkcs1 %d %s %s %s" % (h, b(pn.n), b(pn.e), f.hex()))
        esperado.append(1)
        malo = bytearray(f)
        malo[17] ^= 4
        lineas.append("pkcs1 %d %s %s %s" % (h, b(pn.n), b(pn.e), bytes(malo).hex()))
        esperado.append(0)
        lineas.append("pss %d %s %s %s" % (h, b(pn.n), b(pn.e), f.hex()))   # PKCS #1 no es PSS.
        esperado.append(0)
small = rsa.generate_private_key(public_exponent=65537, key_size=1024)   # Muy corta: se rechaza.
f = small.sign(b"mensaje", padding.PKCS1v15(), hashes.SHA256())
lineas.append("pkcs1 256 %s %s %s" % (b(small.public_key().public_numbers().n), "010001", f.hex()))
esperado.append(0)
for curva, nombre, hs in ((ec.SECP256R1(), "ec256", (256, 384)), (ec.SECP384R1(), "ec384", (384, 256, 512))):
    for i in range(15):
        clave = ec.generate_private_key(curva)
        punto = clave.public_key().public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)
        h = hs[i % len(hs)]
        r, s = utils.decode_dss_signature(clave.sign(b"mensaje", ec.ECDSA(H[h])))
        lineas.append("%s %d %s %s %s" % (nombre, h, punto.hex(), b(r), b(s)))
        esperado.append(1)
        lineas.append("%s %d %s %s %s" % (nombre, h, punto.hex(), b(r), b(s ^ 2)))
        esperado.append(0)
        fuera = bytearray(punto)
        fuera[-1] ^= 1   # Punto que no está en la curva.
        lineas.append("%s %d %s %s %s" % (nombre, h, bytes(fuera).hex(), b(r), b(s)))
        esperado.append(0)
obtenido = correr(p, entrada="\n".join(lineas) + "\n").split()
malas = [l.split()[0] + " " + l.split()[1] for l, e, o in zip(lineas, esperado, obtenido) if str(e) != o]
revisar("firmas (%d casos)" % len(lineas), not malas and len(obtenido) == len(lineas), str(malas[:5]))

# 3. Certificados: las cadenas de prueba.
certs = os.path.join(trabajo, "certificados")
subprocess.run([sys.executable, os.path.join(raiz, "scripts", "hacer-certificados.py"), certs], check=True)
p = compilar("cadena", ["crypto", "sha512", "pk", "x509"])
ahora = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%d%H%M%S")
raices = os.path.join(certs, "pruebas.der")
for cadena, sitio, fecha, quiero in (
        ("bueno-ec", "10.0.2.101", ahora, "0"), ("bueno-ec", "prueba.mone", ahora, "0"),
        ("bueno-ec", "PRUEBA.Mone", ahora, "0"), ("bueno-ec", "otro.prueba.mone", ahora, "-4"),
        ("bueno-ec", "10.0.2.102", ahora, "-4"), ("bueno-ec", "10.0.2.101", "20200101000000", "-3"),
        ("bueno-rsa", "10.0.2.101", ahora, "0"), ("vencido", "10.0.2.101", ahora, "-2"),
        ("otro-sitio", "10.0.2.101", ahora, "-4"), ("desconocido", "10.0.2.101", ahora, "-5"),
        ("sin-permiso", "10.0.2.101", ahora, "-7")):
    r = correr(p, raices, os.path.join(certs, cadena + ".der"), sitio, fecha).strip()
    revisar("cadena %s para %s" % (cadena, sitio), r == quiero, "dio %s, se esperaba %s" % (r, quiero))
bundle = "/etc/ssl/certs/ca-certificates.crt"
if os.path.exists(bundle):
    mozilla = os.path.join(trabajo, "mozilla.der")
    subprocess.run([sys.executable, os.path.join(raiz, "scripts", "hacer-raices.py"), bundle, mozilla],
                   check=True, stdout=subprocess.DEVNULL)
    r = correr(p, mozilla).strip()
    revisar("se entienden todas las autoridades del sistema (%s)" % r, int(r) > 50)
    r = correr(p, mozilla, os.path.join(certs, "bueno-ec.der"), "10.0.2.101", ahora).strip()
    revisar("las autoridades de prueba no están en la lista real", r == "-5")

# 4. Certificados cambiados al azar (AddressSanitizer vigila).
p = compilar("mutar", ["crypto", "sha512", "pk", "x509"])
r = correr(p, raices, os.environ.get("VUELTAS", "3000"), ahora,
           *[os.path.join(certs, c + ".der") for c in ("bueno-ec", "bueno-rsa", "sin-permiso")]).strip()
revisar("certificados alterados", r == "0", "se aceptaron %s" % r)

# 5. TLS 1.3 contra el servidor de prueba (Python ssl con OpenSSL).
p = compilar("tls_cliente", ["crypto", "sha512", "pk", "x509", "aead", "x25519", "tls"])
servidor = os.path.join(raiz, "scripts", "servidor-https.py")
casos = (("bueno-ec", [], "/hola.txt", "OK TLS 1.3, ChaCha20-Poly1305 93"),
         ("bueno-rsa", ["--aes"], "/hola.txt", "OK TLS 1.3, AES-128-GCM 93"),
         ("bueno-ec", [], "/grande.bin", "OK TLS 1.3, ChaCha20-Poly1305 1048620"),
         ("vencido", [], "/hola.txt", "ERROR -46 -2"),
         ("otro-sitio", [], "/hola.txt", "ERROR -46 -4"),
         ("desconocido", [], "/hola.txt", "ERROR -46 -5"),
         ("sin-permiso", [], "/hola.txt", "ERROR -46 -7"),
         ("bueno-ec", ["--tls12"], "/hola.txt", "ERROR -44 0"))
for i, (cert, extra, ruta, quiero) in enumerate(casos):
    puerto = str(24100 + i + (os.getpid() % 500) * 10)
    srv = subprocess.Popen([sys.executable, servidor, os.path.join(certs, cert + ".pem"),
                            os.path.join(certs, cert + ".key"), "--puerto", puerto] + extra,
                           stderr=subprocess.DEVNULL)
    try:
        time.sleep(0.5)
        r = correr(p, raices, puerto, "10.0.2.101", ahora, ruta).strip()
    finally:
        srv.kill()
        srv.wait()
    revisar("TLS %s %s %s" % (cert, " ".join(extra), ruta), r == quiero, "dio '%s'" % r)

print()
if fallos:
    print("FALLARON %d pruebas" % len(fallos))
    sys.exit(1)
print("Todas las pruebas del cifrado salieron bien.")
