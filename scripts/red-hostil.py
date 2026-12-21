#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Prueba de seguridad de la red de MONE: hace de "enrutador" (servidor
DHCP en 192.168.77.1) conectado a MONE por un cable falso (QEMU -netdev
dgram: cada trama Ethernet viaja en un datagrama UDP) y le manda paquetes
malformados o engañosos. MONE debe:

  * no hacer caso a ofertas DHCP falsas o rotas y quedarse con 192.168.77.50,
  * descartar paquetes rotos (sumas malas, largos mentirosos, fragmentos,
    eco a la difusión, paquetes que fingen venir de MONE) sin colgarse,
  * contestar un ping válido,
  * limitar las respuestas a una inundación de pings,
  * no dejar que una respuesta ARP falsa cambie la MAC del enrutador,
  * DNS: no creer respuestas falsas (otro número, otro puerto, otra
    pregunta, nombres con bucles) y resolver prueba.mone a 192.168.77.1,
  * TCP: no dejar que un RST o datos con números falsos corten o ensucien
    una descarga (http://prueba.mone/tcp).

Uso: red-hostil.py <puerto-propio> <puerto-de-qemu> <archivo-resultado>
Escribe "RED HOSTIL: OK" o "RED HOSTIL: FALLO (...)" en el archivo.
"""
import socket
import struct
import sys
import time

MI_PUERTO, PUERTO_QEMU, RESULTADO = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
MAC_ROUTER = bytes.fromhex("525400aabb01")
MAC_MALA = bytes.fromhex("666666666666")
DIFUSION = b"\xff" * 6
IP_ROUTER = socket.inet_aton("192.168.77.1")
IP_MONE = socket.inet_aton("192.168.77.50")

s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind(("127.0.0.1", MI_PUERTO))
s.settimeout(0.2)
fallos = []
mac_mone = None


def mandar(trama):
    s.sendto(trama, ("127.0.0.1", PUERTO_QEMU))


def suma(datos):
    if len(datos) % 2:
        datos += b"\0"
    t = sum(struct.unpack("!%dH" % (len(datos) // 2), datos))
    while t >> 16:
        t = (t & 0xFFFF) + (t >> 16)
    return (~t) & 0xFFFF


def ip(origen, destino, proto, carga, banderas=0x4000, largo=None, ihl=5, suma_mala=False):
    cab = struct.pack("!BBHHHBBH4s4s", 0x40 | ihl, 0, largo or 20 + len(carga), 0x1234, banderas,
                      64, proto, 0, origen, destino)
    c = suma(cab) ^ (0x5555 if suma_mala else 0)
    return cab[:10] + struct.pack("!H", c) + cab[12:] + carga


def eth(destino, tipo, carga, origen=MAC_ROUTER):
    return destino + origen + struct.pack("!H", tipo) + carga


def eco(ident, seq=1, tipo=8):
    m = struct.pack("!BBHHH", tipo, 0, 0, ident, seq) + b"prueba de MONE!!"
    return m[:2] + struct.pack("!H", suma(m)) + m[4:]


def udp(origen, destino, po, pd, datos, largo=None):
    u = struct.pack("!HHHH", po, pd, largo or 8 + len(datos), 0) + datos
    pseudo = origen + destino + struct.pack("!BBH", 0, 17, len(u))
    return u[:6] + struct.pack("!H", suma(pseudo + u)) + u[8:]


def dhcp(xid, chaddr, tipo, yiaddr, opciones_extra=b"", truncar=None):
    cuerpo = struct.pack("!BBBBIHH4s4s4s4s", 2, 1, 6, 0, xid, 0, 0, b"\0" * 4, yiaddr, IP_ROUTER, b"\0" * 4)
    cuerpo += chaddr + b"\0" * 10 + b"\0" * 192 + struct.pack("!I", 0x63825363)
    op = bytes([53, 1, tipo, 54, 4]) + IP_ROUTER + bytes([1, 4, 255, 255, 255, 0, 3, 4]) + IP_ROUTER
    op += bytes([6, 4]) + IP_ROUTER + bytes([51, 4, 0, 0, 0x0E, 0x10])
    p = cuerpo + op + opciones_extra + b"\xff"
    if truncar:
        p = p[:truncar]
    return eth(DIFUSION, 0x0800, ip(IP_ROUTER, b"\xff" * 4, 17, udp(IP_ROUTER, b"\xff" * 4, 67, 68, p)))


def leer():
    try:
        datos, _ = s.recvfrom(4096)
        return datos
    except socket.timeout:
        return None


respuestas = {}        # id de eco -> cuántas respuestas
macs_de_ping = []      # MAC destino de cada ping de MONE al enrutador
envenenado = False
fase = "dhcp"
dns_falsos_mandados = False
tcp = {}               # estado de la conexión de MONE al puerto 80
tcp_ok = False


def tcp_seg(sport, dport, seq, ack, banderas, datos=b"", opciones=b""):
    largo_cab = 20 + len(opciones)
    t = struct.pack("!HHIIBBHHH", sport, dport, seq & 0xFFFFFFFF, ack & 0xFFFFFFFF,
                    (largo_cab // 4) << 4, banderas, 65535, 0, 0) + opciones + datos
    pseudo = IP_ROUTER + IP_MONE + struct.pack("!BBH", 0, 6, len(t))
    t = t[:16] + struct.pack("!H", suma(pseudo + t)) + t[18:]
    return eth(mac_mone, 0x0800, ip(IP_ROUTER, IP_MONE, 6, t))


def dns_respuesta(pregunta, ident, puerto_mone, ip_resp, origen=53, nombre=None, rcode=0, cuerpo=None):
    """Arma una respuesta DNS a la pregunta (bytes de la sección pregunta)."""
    cab = struct.pack("!HHHHHH", ident, 0x8180 | rcode, 1, 0 if ip_resp is None and cuerpo is None else 1, 0, 0)
    q = pregunta if nombre is None else nombre
    r = b""
    if cuerpo is not None:
        r = cuerpo
    elif ip_resp is not None:
        r = b"\xc0\x0c" + struct.pack("!HHIH", 1, 1, 300, 4) + socket.inet_aton(ip_resp)
    datos = cab + q + r
    return eth(mac_mone, 0x0800, ip(IP_ROUTER, IP_MONE, 17, udp(IP_ROUTER, IP_MONE, origen, puerto_mone, datos)))


def nombre_dns(texto):
    return b"".join(bytes([len(p)]) + p.encode() for p in texto.split(".")) + b"\0" + struct.pack("!HH", 1, 1)
fin = time.time() + 150


def atender_arp(t):
    """Contesta las preguntas ARP por el enrutador (con la MAC buena)."""
    if t[12:14] == b"\x08\x06" and t[20:22] == b"\x00\x01" and t[38:42] == IP_ROUTER:
        r = struct.pack("!HHBBH", 1, 0x0800, 6, 4, 2) + MAC_ROUTER + IP_ROUTER + t[22:28] + t[28:32]
        mandar(eth(t[6:12], 0x0806, r))


def hostiles():
    m = mac_mone
    mandar(b"\x01" * 10)                                                       # trama enana
    mandar(eth(m, 0x0800, ip(IP_ROUTER, IP_MONE, 1, eco(0xBAD1), suma_mala=True)))
    mandar(eth(m, 0x0800, ip(IP_ROUTER, IP_MONE, 1, eco(0xBAD2), ihl=15)[:30]))
    mandar(eth(m, 0x0800, ip(IP_ROUTER, IP_MONE, 1, eco(0xBAD3), largo=1000)))
    mandar(eth(m, 0x0800, ip(IP_ROUTER, IP_MONE, 1, eco(0xBAD4), banderas=0x2000)))   # fragmento
    bcast = socket.inet_aton("192.168.77.255")
    mandar(eth(DIFUSION, 0x0800, ip(IP_ROUTER, bcast, 1, eco(0xBAD5))))
    mandar(eth(m, 0x0800, ip(IP_MONE, IP_MONE, 1, eco(0xBAD6))))               # finge ser MONE
    malo = eco(0xBAD7)
    mandar(eth(m, 0x0800, ip(IP_ROUTER, IP_MONE, 1, malo[:2] + b"\0\0" + malo[4:])))  # suma ICMP mala
    mandar(eth(m, 0x0800, ip(IP_ROUTER, IP_MONE, 17, udp(IP_ROUTER, IP_MONE, 9, 68, b"x" * 20, largo=900))))
    mandar(eth(m, 0x0800, ip(IP_ROUTER, IP_MONE, 17, udp(IP_ROUTER, IP_MONE, 9, 4444, b"hola"))))
    mandar(eth(m, 0x86DD, b"\x60" + b"\0" * 60))                               # IPv6 (aún no)
    # Un ACK de DHCP que nadie pidió, con otra dirección: debe ignorarse.
    mandar(dhcp(0x12345678, m, 5, socket.inet_aton("192.168.77.99")))
    # El enrutador pregunta por MONE (así MONE aprende su MAC) y le hace ping.
    pregunta = struct.pack("!HHBBH", 1, 0x0800, 6, 4, 1) + MAC_ROUTER + IP_ROUTER + b"\0" * 6 + IP_MONE
    mandar(eth(DIFUSION, 0x0806, pregunta))
    time.sleep(0.5)
    mandar(eth(m, 0x0800, ip(IP_ROUTER, IP_MONE, 1, eco(0x600D))))             # ping bueno
    time.sleep(0.5)
    for i in range(200):                                                      # inundación
        mandar(eth(m, 0x0800, ip(IP_ROUTER, IP_MONE, 1, eco(0xF100, i))))


while time.time() < fin:
    t = leer()
    if t is None:
        continue
    if len(t) < 14:
        continue
    if mac_mone is None:
        mac_mone = t[6:12]
    atender_arp(t)
    if t[12:14] != b"\x08\x00" or len(t) < 34:
        continue
    proto = t[23]
    carga = t[14 + 20:]
    if proto == 17 and len(carga) >= 8 + 240 and struct.unpack("!H", carga[2:4])[0] == 67:
        d = carga[8:]
        xid = struct.unpack("!I", d[4:8])[0]
        chaddr = d[28:34]
        opciones = d[240:]
        tipo = opciones[2] if opciones[:2] == b"\x35\x01" else None
        if tipo == 1:   # DISCOVER: primero ofertas falsas o rotas, luego la buena.
            mandar(dhcp(xid ^ 1, chaddr, 2, socket.inet_aton("192.168.77.66")))        # otro xid
            mandar(dhcp(xid, chaddr, 2, socket.inet_aton("192.168.77.67"), bytes([1, 200])))  # opción sin fin
            mandar(dhcp(xid, chaddr, 2, socket.inet_aton("192.168.77.68"), truncar=200))  # cortado
            mandar(dhcp(xid, chaddr, 2, socket.inet_aton("127.0.0.1")))                 # IP imposible
            mandar(dhcp(xid, b"\x02" * 6, 2, socket.inet_aton("192.168.77.69")))         # otra MAC
            mandar(dhcp(xid, chaddr, 2, IP_MONE))
        elif tipo == 3:  # REQUEST
            pedida = None
            i = 0
            while i + 1 < len(opciones) and opciones[i] != 255:
                if opciones[i] == 0:
                    i += 1
                    continue
                if opciones[i] == 50:
                    pedida = opciones[i + 2:i + 6]
                i += 2 + opciones[i + 1]
            if pedida != IP_MONE:
                fallos.append("MONE pidio %s y no la oferta buena" % (socket.inet_ntoa(pedida) if pedida else "nada"))
            mandar(dhcp(xid, chaddr, 5, IP_MONE))
            if fase == "dhcp":
                fase = "hostil"
                time.sleep(1)
                hostiles()
    elif proto == 17 and len(carga) >= 8 + 12 and struct.unpack("!H", carga[2:4])[0] == 53:
        puerto = struct.unpack("!H", carga[0:2])[0]
        d = carga[8:]
        ident = struct.unpack("!H", d[0:2])[0]
        pregunta = d[12:]
        if pregunta == nombre_dns("prueba.mone"):
            # Primero respuestas falsas, todas con otra dirección (.66).
            mandar(dns_respuesta(pregunta, ident ^ 0x5555, puerto, "192.168.77.66"))           # otro número
            mandar(dns_respuesta(pregunta, ident, puerto, "192.168.77.66", origen=5353))       # otro puerto
            mandar(dns_respuesta(pregunta, ident, puerto ^ 1, "192.168.77.66"))                # a otro puerto de MONE
            mandar(dns_respuesta(pregunta, ident, puerto, "192.168.77.66", nombre=nombre_dns("otra.mone")))
            # La respuesta empieza en el byte 29 (12 + 17): un puntero a sí misma.
            bucle = b"\xc0\x1d" + struct.pack("!HHIH", 1, 1, 300, 4) + socket.inet_aton("192.168.77.66")
            mandar(dns_respuesta(pregunta, ident, puerto, None, cuerpo=bucle))                 # puntero a sí mismo
            mandar(dns_respuesta(pregunta, ident, puerto, None, cuerpo=b"\xc0\x0c" + struct.pack("!HHIH", 1, 1, 300, 200)))
            ajeno = nombre_dns("otra.mone")[:-4] + struct.pack("!HHIH", 1, 1, 300, 4) + socket.inet_aton("192.168.77.66")
            mandar(dns_respuesta(pregunta, ident, puerto, None, cuerpo=ajeno))             # A de otro nombre
            mandar(dns_respuesta(pregunta, ident, puerto, "192.168.77.1"))
            dns_falsos_mandados = True
        else:
            mandar(dns_respuesta(pregunta, ident, puerto, None, rcode=3))                      # no existe
    elif proto == 6 and len(carga) >= 20 and struct.unpack("!H", carga[2:4])[0] == 80:
        sport = struct.unpack("!H", carga[0:2])[0]
        seq, ack = struct.unpack("!II", carga[4:12])
        banderas = carga[13]
        datos = carga[(carga[12] >> 4) * 4:]
        if banderas & 0x02:      # SYN
            tcp = {"puerto": sport, "mio": 7000, "suyo": seq + 1}
            mandar(tcp_seg(80, sport, 7000, seq + 1, 0x12, opciones=struct.pack("!BBH", 2, 4, 1460)))
        elif tcp and sport == tcp["puerto"] and datos and not tcp.get("contestado"):
            tcp["contestado"] = True
            suyo = seq + len(datos)
            mio = tcp["mio"] + 1
            # Ataques: RST dentro de la ventana pero no exacto, RST lejano, SYN,
            # datos fuera de orden y un ACK de algo que MONE nunca mandó.
            mandar(tcp_seg(80, sport, mio + 5000, 0, 0x04))
            mandar(tcp_seg(80, sport, mio + 9000000, 0, 0x04))
            mandar(tcp_seg(80, sport, mio, suyo, 0x02))
            mandar(tcp_seg(80, sport, mio + 100, suyo, 0x18, b"MALO MALO"))
            mandar(tcp_seg(80, sport, mio, suyo + 99999, 0x10))
            mandar(tcp_seg(80, sport, mio, suyo, 0x10, b"HTTP/1.0 200 OK\r\n\r\n"))
            mandar(tcp_seg(80, sport, mio + 19, suyo, 0x19, b"TCP resistente: OK\n"))
            tcp["fin"] = mio + 19 + 19 + 1
        elif tcp and sport == tcp["puerto"] and banderas & 0x01:   # FIN de MONE
            mandar(tcp_seg(80, sport, tcp["fin"], seq + 1, 0x10))
            tcp_ok = True
        if tcp_ok and len(macs_de_ping) >= 4:
            break
    elif proto == 1 and len(carga) >= 8:
        tipo, ident, seq = carga[0], struct.unpack("!H", carga[4:6])[0], struct.unpack("!H", carga[6:8])[0]
        if tipo == 0:
            respuestas[ident] = respuestas.get(ident, 0) + 1
        elif tipo == 8 and t[30:34] == IP_ROUTER:
            # Ping de MONE al enrutador: se contesta; después del primero se
            # intenta envenenar su tabla ARP.
            macs_de_ping.append(t[0:6])
            r = bytes([0, 0, 0, 0]) + carga[4:]
            r = r[:2] + struct.pack("!H", suma(r)) + r[4:]
            mandar(eth(mac_mone, 0x0800, ip(IP_ROUTER, IP_MONE, 1, r)))
            if not envenenado:
                envenenado = True
                falsa = struct.pack("!HHBBH", 1, 0x0800, 6, 4, 2) + MAC_MALA + IP_ROUTER + mac_mone + IP_MONE
                mandar(eth(mac_mone, 0x0806, falsa, origen=MAC_MALA))
                pregunta = struct.pack("!HHBBH", 1, 0x0800, 6, 4, 1) + MAC_MALA + IP_ROUTER + b"\0" * 6 + IP_MONE
                mandar(eth(DIFUSION, 0x0806, pregunta, origen=MAC_MALA))
            if len(macs_de_ping) >= 4 and tcp_ok:
                break

if fase != "hostil":
    fallos.append("MONE no completo el DHCP")
for malo in range(0xBAD1, 0xBAD8):
    if respuestas.get(malo):
        fallos.append("contesto un paquete roto (%x)" % malo)
if not respuestas.get(0x600D):
    fallos.append("no contesto un ping valido")
inundacion = respuestas.get(0xF100, 0)
if inundacion == 0 or inundacion > 110:
    fallos.append("contesto %d de 200 pings de una inundacion" % inundacion)
if len(macs_de_ping) < 4:
    fallos.append("solo llegaron %d pings de MONE" % len(macs_de_ping))
if not dns_falsos_mandados:
    fallos.append("MONE no pregunto por prueba.mone")
if not tcp_ok:
    fallos.append("la descarga TCP no termino bien")
if any(m != MAC_ROUTER for m in macs_de_ping):
    fallos.append("una respuesta ARP falsa cambio la MAC del enrutador")

with open(RESULTADO, "w") as f:
    f.write("RED HOSTIL: OK\n" if not fallos else "RED HOSTIL: FALLO (%s)\n" % "; ".join(fallos))
    f.write("respuestas a la inundacion: %d de 200\n" % inundacion)
