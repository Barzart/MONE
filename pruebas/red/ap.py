#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Un punto de acceso wifi de mentira para probar kernel/src/wifi.c en Linux.

El punto de acceso está hecho con hashlib y la biblioteca cryptography (no
con el código de MONE): balizas, autenticación, asociación, el saludo de 4
pasos de WPA2, CCMP, cambio de clave de grupo... y también ataques: tramas
repetidas o alteradas, sin cifrar, un mensaje 3 repetido (KRACK), uno que
intenta bajar el cifrado, contraseña equivocada, redes WPA3 y basura al azar.

  python3 pruebas/red/ap.py <programa de prueba>   (lo corre make prueba-red)"""
import hashlib
import hmac
import os
import random
import struct
import subprocess
import sys

from cryptography.hazmat.primitives.ciphers.aead import AESCCM
from cryptography.hazmat.primitives.keywrap import aes_key_wrap

PROG = sys.argv[1]
AP = bytes.fromhex("020000000001")
STA = bytes.fromhex("020000000002")
CANAL = 6
RSN = bytes.fromhex("30140100000fac040100000fac040100000fac020000")
RSN_WPA3 = bytes.fromhex("30140100000fac040100000fac040100000fac08c000")
RSN_TKIP = bytes.fromhex("30140100000fac020100000fac040100000fac020000")
LLC = bytes.fromhex("aaaa03000000")
fallos = []
rnd = random.Random(1234)

IDLE, SCANNING, AUTH, ASSOC, HANDSHAKE, CONNECTED = range(6)
R_OK, R_NOT_FOUND, R_TIMEOUT, R_REFUSED, R_PASSWORD, R_UNSUPPORTED, R_LOST = range(7)


def revisar(nombre, bien, detalle=""):
    print(("bien  " if bien else "MAL   ") + nombre + ("" if bien else "  " + str(detalle)))
    if not bien:
        fallos.append(nombre)


class Sta:
    """El programa de prueba con el wifi de MONE."""

    def __init__(self):
        env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0")
        self.p = subprocess.Popen([PROG], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env=env)

    def cmd(self, linea):
        self.p.stdin.write(linea + "\n")
        self.p.stdin.flush()
        salida = []
        while True:
            l = self.p.stdout.readline()
            if l == "":
                raise SystemExit("el programa de prueba se cayó (ver arriba): " + linea[:60])
            l = l.strip()
            if l == ".":
                return salida
            salida.append(l)

    def rx(self, trama, canal=CANAL, rssi=-40):
        return self.cmd("rx %s %d %d" % (trama.hex() or "00", canal, rssi))

    def tick(self, n=1):
        return self.cmd("tick %d" % n)

    def state(self):
        s = self.cmd("state")[0].split()
        return int(s[1]), int(s[2])

    def close(self):
        self.p.stdin.close()
        r = self.p.wait()
        revisar("el programa terminó bien (sin errores de memoria)", r == 0, r)


def txs(salida):
    return [bytes.fromhex(l[3:]) for l in salida if l.startswith("tx ")]


def eths(salida):
    return [bytes.fromhex(l[4:]) for l in salida if l.startswith("eth ")]


# ---- Tramas ----

seq = 0


def mgmt(subtipo, cuerpo, da=STA):
    global seq
    seq += 1
    return bytes([subtipo << 4, 0]) + b"\0\0" + da + AP + AP + struct.pack("<H", seq << 4) + cuerpo


def ie(i, d):
    return bytes([i, len(d)]) + d


def baliza(ssid, rsn=RSN, privado=True, bssid=AP):
    cuerpo = b"\0" * 8 + struct.pack("<HH", 100, 0x0001 | (0x0010 if privado else 0))
    cuerpo += ie(0, ssid) + ie(1, bytes([0x82, 0x84, 0x8b, 0x96])) + ie(3, bytes([CANAL]))
    if rsn:
        cuerpo += rsn
    return bytes([0x80, 0]) + b"\0\0" + b"\xff" * 6 + bssid + bssid + b"\0\0" + cuerpo


def datos_ap(da, sa, cuerpo, protegida=False):
    global seq
    seq += 1
    return bytes([0x08, 0x02 | (0x40 if protegida else 0)]) + b"\0\0" + da + AP + sa + struct.pack("<H", seq << 4) + cuerpo


def ccmp(tk, h, pn, claro, keyid=0, qos=None):
    """Cifra el cuerpo de una trama de datos con cabecera h (sin el bit protegido puesto aún)."""
    fc0 = h[0]
    fc1 = h[1] | 0x40
    aad = bytes([fc0 & 0x8F, (fc1 & ~0x38) & 0xFF]) + h[4:22] + bytes([h[22] & 0x0F, 0])
    prioridad = 0
    if qos is not None:
        aad += bytes([qos & 0x0F, 0])
        prioridad = qos & 0x0F
    nonce = bytes([prioridad]) + h[10:16] + pn.to_bytes(6, "big")
    cabe = bytes([pn & 0xFF, (pn >> 8) & 0xFF, 0, 0x20 | (keyid << 6)]) + (pn >> 16).to_bytes(4, "little")
    return cabe + AESCCM(tk, tag_length=8).encrypt(nonce, claro, aad)


def datos_cifrados(tk, da, sa, cuerpo, pn, keyid=0, qos=None):
    global seq
    seq += 1
    fc0 = 0x88 if qos is not None else 0x08
    h = bytes([fc0, 0x02]) + b"\0\0" + da + AP + sa + struct.pack("<H", seq << 4)
    if qos is not None:
        h += bytes([qos, 0])
    c = ccmp(tk, h, pn, cuerpo, keyid, qos)
    return bytes([h[0], h[1] | 0x40]) + h[2:] + c


def descifrar_sta(tk, f):
    """Lo que manda MONE: revisa y descifra con cryptography."""
    assert f[1] & 0x40, "trama sin cifrar"
    h = f[:24]
    c = f[24:]
    pn = c[0] | c[1] << 8 | int.from_bytes(c[4:8], "little") << 16
    aad = bytes([h[0] & 0x8F, (h[1] & ~0x38) & 0xFF | 0x40]) + h[4:22] + bytes([h[22] & 0x0F, 0])
    nonce = b"\0" + h[10:16] + pn.to_bytes(6, "big")
    return pn, AESCCM(tk, tag_length=8).decrypt(nonce, c[8:], aad)


# ---- WPA2 ----

def prf(k, etiqueta, datos, n):
    s = b""
    i = 0
    while len(s) < n:
        s += hmac.new(k, etiqueta + b"\0" + datos + bytes([i]), hashlib.sha1).digest()
        i += 1
    return s[:n]


def ptk(pmk, anonce, snonce):
    d = min(AP, STA) + max(AP, STA) + min(anonce, snonce) + max(anonce, snonce)
    k = prf(pmk, b"Pairwise key expansion", d, 48)
    return k[:16], k[16:32], k[32:48]


def eapol(info, replay, nonce=b"\0" * 32, datos=b"", kck=None, rsc=b"\0" * 8, version=2):
    cuerpo = bytes([2]) + struct.pack(">HHQ", info, 16 if info & 0x08 else 0, replay) + nonce + b"\0" * 16 + rsc
    cuerpo += b"\0" * 8 + b"\0" * 16 + struct.pack(">H", len(datos)) + datos
    m = bytes([version, 3]) + struct.pack(">H", len(cuerpo)) + cuerpo
    if kck:
        mic = hmac.new(kck, m, hashlib.sha1).digest()[:16]
        m = m[:4 + 77] + mic + m[4 + 93:]
    return m


def mic_bien(kck, m):
    cero = m[:4 + 77] + b"\0" * 16 + m[4 + 93:]
    return hmac.compare_digest(hmac.new(kck, cero, hashlib.sha1).digest()[:16], m[4 + 77:4 + 93])


def envolver(kek, datos):
    if len(datos) % 8 or len(datos) < 16:
        datos += b"\xdd" + b"\0" * ((8 - (len(datos) + 1) % 8) % 8)
    return aes_key_wrap(kek, datos)


def kde_gtk(keyid, gtk):
    return bytes([0xdd, 6 + len(gtk), 0x00, 0x0f, 0xac, 0x01, keyid, 0]) + gtk


def eapol_de(f):
    """El EAPOL de una trama de datos sin cifrar de MONE."""
    assert f[0] == 0x08 and f[1] & 0x01, "no es una trama de datos hacia el AP"
    cuerpo = f[24:]
    assert cuerpo[:6] == LLC and cuerpo[6:8] == b"\x88\x8e", "no es EAPOL"
    return cuerpo[8:]


class Red:
    """Un punto de acceso WPA2 con su estado."""

    def __init__(self, sta, ssid=b"Casa MONE", clave=b"camaron123", rsn=RSN):
        self.sta, self.ssid, self.rsn = sta, ssid, rsn
        self.pmk = hashlib.pbkdf2_hmac("sha1", clave, ssid, 4096, 32)
        self.replay = 1
        self.gtk = os.urandom(16)
        self.gtk_id = 1

    def unirse(self, clave_sta=None, esperar_ok=True):
        sta = self.sta
        clave_sta = clave_sta or b"camaron123"
        s = sta.cmd("connect %s %s" % (self.ssid.hex(), clave_sta.hex()))
        s = sta.tick()
        revisar("busca redes al conectar", "scan" in s, s)
        sta.rx(baliza(self.ssid, self.rsn))
        sta.cmd("scandone")
        s = sta.tick()
        t = txs(s)
        ok = "chan %d" % CANAL in s and t and t[0][0] == 0xb0 and t[0][24:30] == bytes([0, 0, 1, 0, 0, 0])
        revisar("se pone en el canal y pide autenticacion", ok, s)
        if not ok:
            return False
        s = sta.rx(mgmt(0xb, struct.pack("<HHH", 0, 2, 0)))
        t = txs(s)
        ok = t and t[0][0] == 0x00 and self.rsn in t[0] and self.ssid in t[0]
        revisar("pide asociarse con su RSN (CCMP + PSK)", ok, s)
        s = sta.rx(mgmt(0x1, struct.pack("<HHH", 0x0011, 0, 0xc001) + ie(1, bytes([0x82]))))
        revisar("avisa al controlador que se unio (AID 1)", "joined 1" in s, s)
        return self.saludo(esperar_ok)

    def saludo(self, esperar_ok=True):
        sta = self.sta
        self.anonce = os.urandom(32)
        self.replay += 1
        m1 = eapol(0x008a, self.replay, self.anonce)
        s = sta.rx(datos_ap(STA, AP, LLC + b"\x88\x8e" + m1))
        t = txs(s)
        if not t:
            revisar("contesta el mensaje 1", False, s)
            return False
        m2 = eapol_de(t[0])
        snonce = m2[4 + 13:4 + 45]
        self.kck, self.kek, self.tk = ptk(self.pmk, self.anonce, snonce)
        bien = mic_bien(self.kck, m2)
        if not esperar_ok:
            return bien
        revisar("mensaje 2: MIC correcto, mismo contador, su RSN", bien and struct.unpack(">Q", m2[4 + 5:4 + 13])[0] == self.replay
                and m2[4 + 95:] == RSN, m2.hex())
        self.replay += 1
        datos = envolver(self.kek, self.rsn + kde_gtk(self.gtk_id, self.gtk))
        self.m3 = eapol(0x13ca, self.replay, self.anonce, datos, self.kck, rsc=b"\0" * 8)
        s = sta.rx(datos_ap(STA, AP, LLC + b"\x88\x8e" + self.m3))
        t = txs(s)
        ok = len(t) == 1 and mic_bien(self.kck, eapol_de(t[0])) and t[0][1] & 0x40 == 0
        revisar("mensaje 4: MIC correcto (sin cifrar)", ok, s)
        st = sta.state()
        revisar("conectado", st == (CONNECTED, R_OK), st)
        self.pn = 0
        self.gpn = 0
        return st == (CONNECTED, R_OK)

    def mandar(self, cuerpo, tipo=b"\x08\x06", pn=None, qos=None):
        if pn is None:
            self.pn += 1
            pn = self.pn
        return datos_cifrados(self.tk, STA, AP, LLC + tipo + cuerpo, pn, qos=qos)

    def difundir(self, cuerpo, pn=None, gtk=None, keyid=None):
        if pn is None:
            self.gpn += 1
            pn = self.gpn
        return datos_cifrados(gtk or self.gtk, b"\xff" * 6, bytes.fromhex("020000000099"), LLC + b"\x08\x00" + cuerpo, pn,
                              keyid=self.gtk_id if keyid is None else keyid)


def llega(sta, trama):
    sta.rx(trama)
    return eths(sta.tick())


# ---- Las pruebas ----

def prueba_normal():
    print("-- Red WPA2 normal")
    sta = Sta()
    red = Red(sta)
    if not red.unirse():
        sta.close()
        return
    e = llega(sta, red.mandar(b"hola desde el AP"))
    revisar("recibe una trama cifrada", e == [STA + AP + b"\x08\x06" + b"hola desde el AP"], e)
    e = llega(sta, red.mandar(b"con QoS", qos=5))
    revisar("recibe una trama QoS cifrada", e == [STA + AP + b"\x08\x06" + b"con QoS"], e)
    e = llega(sta, red.difundir(b"para todos"))
    revisar("recibe una difusion (clave de grupo)", e == [b"\xff" * 6 + bytes.fromhex("020000000099") + b"\x08\x00para todos"], e)

    # Lo que MONE manda va cifrado y el AP lo puede leer.
    s = sta.cmd("send " + (AP + STA + b"\x08\x00" + b"x" * 100).hex())
    t = txs(s)
    try:
        pn, claro = descifrar_sta(red.tk, t[0])
        ok = claro == LLC + b"\x08\x00" + b"x" * 100 and pn == 1
    except Exception as ex:
        ok, claro = False, ex
    revisar("manda cifrado y el AP lo descifra", ok, claro)
    s = sta.cmd("send " + (AP + STA + b"\x08\x00" + b"y").hex())
    pn2, _ = descifrar_sta(red.tk, txs(s)[0])
    revisar("el PN de lo que manda sube", pn2 == 2, pn2)
    s = sta.cmd("send " + (AP + STA + b"\x88\x8e" + b"z" * 99).hex())
    revisar("la pila de red no puede mandar EAPOL", txs(s) == [], s)
    s = sta.cmd("send " + (AP + bytes.fromhex("020000000077") + b"\x08\x00" + b"z").hex())
    revisar("no manda tramas con otra MAC de origen", txs(s) == [], s)

    # Ataques.
    vieja = red.mandar(b"repetida")
    llega(sta, vieja)
    revisar("tira una trama repetida (mismo PN)", llega(sta, vieja) == [])
    revisar("tira una trama con PN viejo", llega(sta, red.mandar(b"vieja", pn=1)) == [])
    mal = bytearray(red.mandar(b"alterada"))
    mal[30] ^= 1
    revisar("tira una trama alterada", llega(sta, bytes(mal)) == [])
    mal = bytearray(red.mandar(b"cabecera alterada"))
    mal[16] ^= 1   # Dirección de origen (va en la AAD).
    revisar("tira una trama con la cabecera alterada", llega(sta, bytes(mal)) == [])
    revisar("tira datos sin cifrar con las claves puestas", llega(sta, datos_ap(STA, AP, LLC + b"\x08\x00abc")) == [])
    revisar("tira una trama cifrada con otra clave", llega(sta, datos_cifrados(os.urandom(16), STA, AP, LLC + b"\x08\x00x", 999)) == [])
    revisar("tira tramas de otro punto de acceso", llega(sta, bytes([0x08, 0x02]) + b"\0\0" + STA + bytes(5) + b"\x07" + AP + b"\0\0" + b"x" * 30) == [])
    e = llega(sta, red.mandar(b"sigue bien"))
    revisar("despues de los ataques sigue recibiendo", len(e) == 1, e)

    # KRACK: el mensaje 3 otra vez (contador nuevo). Contesta pero no reinicia la clave.
    red.replay += 1
    m3 = eapol(0x13ca, red.replay, red.anonce, envolver(red.kek, red.rsn + kde_gtk(red.gtk_id, red.gtk)), red.kck)
    s = sta.rx(red.mandar(LLC[0:0] + m3, tipo=b"\x88\x8e"))
    t = txs(s)
    revisar("mensaje 3 repetido: contesta con el mensaje 4 (cifrado)", len(t) == 1 and t[0][1] & 0x40, s)
    revisar("mensaje 3 repetido: no reinicia la clave (PN 1 sigue siendo viejo)", llega(sta, red.mandar(b"pn1", pn=1)) == [])
    s = sta.cmd("send " + (AP + STA + b"\x08\x00" + b"w").hex())
    pn3, _ = descifrar_sta(red.tk, txs(s)[0])
    revisar("mensaje 3 repetido: el PN de envio no vuelve a empezar", pn3 == 4, pn3)   # 3 fue el mensaje 4
    # El mismo mensaje 3 (mismo contador): se ignora.
    s = sta.rx(red.mandar(m3, tipo=b"\x88\x8e"))
    revisar("mensaje 3 con contador viejo: se ignora", txs(s) == [], s)

    # Clave de grupo nueva.
    nueva, red.gtk_id = os.urandom(16), 2
    red.replay += 1
    g1 = eapol(0x1382, red.replay, datos=envolver(red.kek, kde_gtk(2, nueva)), kck=red.kck)
    s = sta.rx(red.mandar(g1, tipo=b"\x88\x8e"))
    t = txs(s)
    ok = False
    if t:
        _, claro = descifrar_sta(red.tk, t[0])
        ok = claro[6:8] == b"\x88\x8e" and mic_bien(red.kck, claro[8:])
    revisar("clave de grupo nueva: contesta (cifrado, MIC bien)", ok, s)
    e = llega(sta, red.difundir(b"con la nueva", pn=1, gtk=nueva, keyid=2))
    revisar("recibe difusion con la clave de grupo nueva", len(e) == 1, e)
    e = llega(sta, red.difundir(b"con la nueva", pn=1, gtk=nueva, keyid=2))
    revisar("tira la difusion repetida", e == [], e)
    g1 = eapol(0x1382, red.replay + 1, datos=envolver(red.kek, kde_gtk(2, nueva)), kck=os.urandom(16))
    s = sta.rx(red.mandar(g1, tipo=b"\x88\x8e"))
    revisar("clave de grupo con MIC malo: se ignora", txs(s) == [], s)

    # El AP nos saca.
    sta.rx(mgmt(0xc, struct.pack("<H", 3)))
    st = sta.state()
    revisar("el AP nos saca: desconectado", st == (IDLE, R_LOST), st)
    revisar("desconectado no entrega nada", llega(sta, red.mandar(b"ya no")) == [])
    sta.close()


def prueba_clave_mala():
    print("-- Contrasena equivocada")
    sta = Sta()
    red = Red(sta)
    bien = red.unirse(clave_sta=b"otraclave99", esperar_ok=False)
    revisar("el AP ve el MIC del mensaje 2 malo", not bien)
    sta.tick(600)
    st = sta.state()
    revisar("tras 5 s sin mensaje 3: contrasena equivocada", st == (IDLE, R_PASSWORD), st)
    sta.close()


def prueba_rebaja():
    print("-- Mensaje 3 con otro RSN (intento de bajar el cifrado)")
    sta = Sta()
    red = Red(sta)
    red.unirse(esperar_ok=False)
    red.replay += 1
    falso = bytes.fromhex("30140100000fac020100000fac020100000fac020000")
    m3 = eapol(0x13ca, red.replay, red.anonce, envolver(red.kek, falso + kde_gtk(1, red.gtk)), red.kck)
    s = sta.rx(datos_ap(STA, AP, LLC + b"\x88\x8e" + m3))
    t = txs(s)
    revisar("no manda el mensaje 4 y se va", t and t[0][0] == 0xc0, s)
    st = sta.state()
    revisar("queda desconectado (la red no nos dejo entrar)", st == (IDLE, R_REFUSED), st)
    sta.close()

    print("-- Mensaje 3 con MIC malo o ANonce cambiado")
    sta = Sta()
    red = Red(sta)
    red.unirse(esperar_ok=False)
    red.replay += 1
    datos = envolver(red.kek, red.rsn + kde_gtk(1, red.gtk))
    for nombre, m3 in [("MIC malo", eapol(0x13ca, red.replay, red.anonce, datos, os.urandom(16))),
                       ("ANonce cambiado", eapol(0x13ca, red.replay, os.urandom(32), datos, red.kck))]:
        s = sta.rx(datos_ap(STA, AP, LLC + b"\x88\x8e" + m3))
        revisar("mensaje 3 con %s: se ignora" % nombre, txs(s) == [] and sta.state()[0] == HANDSHAKE, s)
    sta.close()


def prueba_redes():
    print("-- Redes que MONE no maneja")
    for nombre, rsn, privado in [("WPA3", RSN_WPA3, True), ("grupo TKIP", RSN_TKIP, True), ("WEP", b"", True)]:
        sta = Sta()
        sta.cmd("connect %s %s" % (b"Vecino".hex(), b"camaron123".hex()))
        sta.tick()
        sta.rx(baliza(b"Vecino", rsn, privado))
        sta.cmd("scandone")
        s = sta.tick()
        st = sta.state()
        revisar("%s: no intenta conectarse" % nombre, st == (IDLE, R_UNSUPPORTED) and txs(s) == [], (st, s))
        sta.close()

    print("-- Red que no existe")
    sta = Sta()
    sta.cmd("connect %s -" % b"Nadie".hex())
    sta.tick()
    sta.rx(baliza(b"Otra", None, False))
    sta.cmd("scandone")
    sta.tick()
    revisar("no encontrada", sta.state() == (IDLE, R_NOT_FOUND), sta.state())
    sta.close()

    print("-- Red abierta")
    sta = Sta()
    sta.cmd("connect %s -" % b"Cafe".hex())
    sta.tick()
    sta.rx(baliza(b"Cafe", None, False))
    sta.cmd("scandone")
    s = sta.tick()
    sta.rx(mgmt(0xb, struct.pack("<HHH", 0, 2, 0)))
    sta.rx(mgmt(0x1, struct.pack("<HHH", 0x0001, 0, 0xc003)))
    revisar("abierta: conectada", sta.state() == (CONNECTED, R_OK), sta.state())
    e = llega(sta, datos_ap(STA, AP, LLC + b"\x08\x00hola"))
    revisar("abierta: recibe sin cifrar", e == [STA + AP + b"\x08\x00hola"], e)
    s = sta.cmd("send " + (AP + STA + b"\x08\x00" + b"q").hex())
    t = txs(s)
    revisar("abierta: manda sin cifrar", t and not t[0][1] & 0x40 and t[0][24:] == LLC + b"\x08\x00q", s)
    sta.close()

    print("-- Contrasena para red abierta, sin contrasena para red WPA2, clave invalida")
    sta = Sta()
    s = sta.cmd("connect %s %s" % (b"Casa".hex(), b"corta".hex()))
    revisar("contrasena de menos de 8 letras: rechazada enseguida", s == ["connect %d" % R_PASSWORD], s)
    sta.cmd("connect %s -" % b"Casa".hex())
    sta.tick()
    sta.rx(baliza(b"Casa"))
    sta.cmd("scandone")
    s = sta.tick()
    revisar("sin contrasena a una red WPA2: no se conecta", sta.state() == (IDLE, R_PASSWORD) and txs(s) == [], sta.state())
    sta.close()

    print("-- La red no contesta")
    sta = Sta()
    sta.cmd("connect %s %s" % (b"Lejos".hex(), b"camaron123".hex()))
    sta.tick()
    sta.rx(baliza(b"Lejos"))
    sta.cmd("scandone")
    n = 0
    for _ in range(10):
        n += len(txs(sta.tick(100)))
    revisar("reintenta 3 veces y se rinde", sta.state() == (IDLE, R_TIMEOUT) and n == 3, (sta.state(), n))
    sta.close()


def prueba_basura():
    print("-- Basura al azar (AddressSanitizer vigila)")
    sta = Sta()
    red = Red(sta)
    red.unirse()
    buenas = [baliza(b"Casa MONE"), red.mandar(b"x" * 50), red.difundir(b"y"), mgmt(0x1, b"\0" * 6),
              datos_ap(STA, AP, LLC + b"\x88\x8e" + eapol(0x13ca, 99, datos=b"\0" * 40)), mgmt(0xb, b"\0" * 6)]
    for i in range(4000):
        if i % 3 == 0:
            t = bytes(rnd.randrange(256) for _ in range(rnd.randrange(0, 300)))
        else:
            t = bytearray(rnd.choice(buenas))
            for _ in range(rnd.randrange(1, 6)):
                if t and rnd.random() < 0.7:
                    t[rnd.randrange(len(t))] = rnd.randrange(256)
                else:
                    t = t[:rnd.randrange(len(t) + 1)]
            t = bytes(t)
        sta.rx(t)
        if i % 50 == 0:
            sta.tick()
    revisar("4000 tramas rotas sin problemas", True)
    sta.close()


prueba_normal()
prueba_clave_mala()
prueba_rebaja()
prueba_redes()
prueba_basura()
print()
if fallos:
    print("FALLARON %d pruebas del wifi" % len(fallos))
    sys.exit(1)
print("Todas las pruebas del wifi salieron bien.")
