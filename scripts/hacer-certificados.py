#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Certificados de prueba para HTTPS (scripts/test-boot.sh).

  hacer-certificados.py <carpeta>

Crea dos autoridades de prueba (una ECDSA P-384 con una intermedia, y una
RSA 4096) y certificados de servidor para 10.0.2.101: buenos, vencidos, de
otro sitio, de una autoridad desconocida y firmados por quien no es
autoridad. pruebas.der (las dos raíces) va SOLO en los discos de prueba, en
/sistema/certificados; un MONE de verdad nunca confía en ellas.

Necesita python3-cryptography."""
import datetime
import ipaddress
import os
import sys

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec, rsa
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID

carpeta = sys.argv[1]
os.makedirs(carpeta, exist_ok=True)
ahora = datetime.datetime.now(datetime.timezone.utc)
dia = datetime.timedelta(days=1)


def nombre(texto):
    return x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, texto),
                      x509.NameAttribute(NameOID.ORGANIZATION_NAME, "MONE pruebas")])


def firmar(sujeto, clave_publica, emisor, clave_emisor, hash_, ca=False, largo=None,
           antes=None, despues=None, ips=(), dns=(), eku=True):
    b = (x509.CertificateBuilder()
         .subject_name(nombre(sujeto))
         .issuer_name(nombre(emisor))
         .public_key(clave_publica)
         .serial_number(x509.random_serial_number())
         .not_valid_before(antes or ahora - dia)
         .not_valid_after(despues or ahora + 3650 * dia))
    b = b.add_extension(x509.BasicConstraints(ca=ca, path_length=largo), critical=True)
    b = b.add_extension(x509.KeyUsage(digital_signature=not ca, content_commitment=False,
                                      key_encipherment=False, data_encipherment=False,
                                      key_agreement=False, key_cert_sign=ca, crl_sign=ca,
                                      encipher_only=False, decipher_only=False), critical=True)
    nombres = [x509.IPAddress(ipaddress.IPv4Address(i)) for i in ips] + [x509.DNSName(d) for d in dns]
    if nombres:
        b = b.add_extension(x509.SubjectAlternativeName(nombres), critical=False)
    if eku and not ca:
        b = b.add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]), critical=False)
    return b.sign(clave_emisor, hash_)


def guardar(archivo, certs, clave=None):
    with open(os.path.join(carpeta, archivo + ".pem"), "wb") as f:
        for c in certs:
            f.write(c.public_bytes(serialization.Encoding.PEM))
    if clave is not None:
        with open(os.path.join(carpeta, archivo + ".key"), "wb") as f:
            f.write(clave.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                        serialization.NoEncryption()))
    with open(os.path.join(carpeta, archivo + ".der"), "wb") as f:
        for c in certs:
            f.write(c.public_bytes(serialization.Encoding.DER))


IP = ["10.0.2.101"]
DNS = ["prueba.mone"]

# Autoridad ECDSA (como Let's Encrypt): raíz P-384, intermedia P-384, hoja P-256.
k_raiz = ec.generate_private_key(ec.SECP384R1())
raiz = firmar("Raiz EC de prueba", k_raiz.public_key(), "Raiz EC de prueba", k_raiz, hashes.SHA384(), ca=True)
k_inter = ec.generate_private_key(ec.SECP384R1())
inter = firmar("Intermedia EC de prueba", k_inter.public_key(), "Raiz EC de prueba", k_raiz, hashes.SHA384(),
               ca=True, largo=0)
k_hoja = ec.generate_private_key(ec.SECP256R1())
hoja = firmar("10.0.2.101", k_hoja.public_key(), "Intermedia EC de prueba", k_inter, hashes.SHA384(), ips=IP, dns=DNS)
guardar("bueno-ec", [hoja, inter], k_hoja)

# Autoridad RSA 4096 que firma directo una hoja RSA 2048.
k_rraiz = rsa.generate_private_key(public_exponent=65537, key_size=4096)
rraiz = firmar("Raiz RSA de prueba", k_rraiz.public_key(), "Raiz RSA de prueba", k_rraiz, hashes.SHA256(), ca=True)
k_rhoja = rsa.generate_private_key(public_exponent=65537, key_size=2048)
rhoja = firmar("10.0.2.101", k_rhoja.public_key(), "Raiz RSA de prueba", k_rraiz, hashes.SHA256(), ips=IP, dns=DNS)
guardar("bueno-rsa", [rhoja], k_rhoja)

# Vencido (venció hace un año).
k = ec.generate_private_key(ec.SECP256R1())
c = firmar("10.0.2.101", k.public_key(), "Intermedia EC de prueba", k_inter, hashes.SHA384(), ips=IP,
           antes=ahora - 800 * dia, despues=ahora - 365 * dia)
guardar("vencido", [c, inter], k)

# De otro sitio.
k = ec.generate_private_key(ec.SECP256R1())
c = firmar("otro.ejemplo", k.public_key(), "Intermedia EC de prueba", k_inter, hashes.SHA384(), dns=["otro.ejemplo"])
guardar("otro-sitio", [c, inter], k)

# De una autoridad que MONE no conoce (mismo nombre que la buena: no basta con el nombre).
k_falsa = ec.generate_private_key(ec.SECP384R1())
k = ec.generate_private_key(ec.SECP256R1())
c = firmar("10.0.2.101", k.public_key(), "Raiz EC de prueba", k_falsa, hashes.SHA384(), ips=IP)
guardar("desconocido", [c], k)

# Una hoja normal (no autoridad) que firma otro certificado.
k_falso = ec.generate_private_key(ec.SECP256R1())
falso = firmar("10.0.2.101", k_falso.public_key(), "Intermedia EC de prueba", k_inter, hashes.SHA384(), ips=IP)
k = ec.generate_private_key(ec.SECP256R1())
c = firmar("10.0.2.101", k.public_key(), "10.0.2.101", k_falso, hashes.SHA256(), ips=IP)
guardar("sin-permiso", [c, falso, inter], k)

# Las raíces de prueba, para /sistema/certificados del disco de prueba.
with open(os.path.join(carpeta, "pruebas.der"), "wb") as f:
    f.write(raiz.public_bytes(serialization.Encoding.DER))
    f.write(rraiz.public_bytes(serialization.Encoding.DER))
