#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Lista de autoridades de confianza para HTTPS en MONE.

  hacer-raices.py <ca-certificates.crt> <salida.der>

Toma el paquete de certificados raíz del sistema donde se compila (en
Debian y Ubuntu, el paquete ca-certificates: la lista de Mozilla para
servidores web) y lo guarda como DER seguidos, que es lo que lee el kernel
(certstore.c) desde /sistema/certificados."""
import re
import ssl
import sys

pem = open(sys.argv[1]).read()
bloques = re.findall(r"-----BEGIN CERTIFICATE-----.*?-----END CERTIFICATE-----", pem, re.S)
with open(sys.argv[2], "wb") as f:
    for b in bloques:
        f.write(ssl.PEM_cert_to_DER_cert(b))
print("%d autoridades" % len(bloques))
