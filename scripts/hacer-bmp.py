#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Hace las dos imágenes BMP de prueba de dibujos.exe:
#   colores24.bmp: 64x48, 24 bits, cuatro franjas (rojo, verde, azul, naranja).
#   paleta8.bmp:   32x32, 8 bits con paleta de 4 colores, un tablero.
# Uso: hacer-bmp.py CARPETA
import struct
import sys

def bmp(width, height, bpp, rows, palette=b""):
    stride = (width * bpp // 8 + 3) & ~3
    pixels = b""
    for row in reversed(rows):  # BMP guarda de abajo hacia arriba.
        pixels += row + b"\0" * (stride - len(row))
    offset = 14 + 40 + len(palette)
    head = struct.pack("<2sIHHI", b"BM", offset + len(pixels), 0, 0, offset)
    info = struct.pack("<IiiHHIIiiII", 40, width, height, 1, bpp, 0, len(pixels), 2835, 2835,
                       len(palette) // 4, 0)
    return head + info + palette + pixels

franjas = [(0xe5, 0x39, 0x35), (0x43, 0xa0, 0x47), (0x1e, 0x6f, 0xd9), (0xff, 0x98, 0x00)]
rows = []
for y in range(48):
    row = b""
    for x in range(64):
        r, g, b = franjas[x // 16]
        row += bytes((b, g, r))
    rows.append(row)
colores = bmp(64, 48, 24, rows)

paleta = bytes((0xff, 0xff, 0xff, 0, 0x30, 0x30, 0x30, 0, 0x3a, 0xa8, 0xff, 0, 0xb8, 0x5f, 0x2d, 0))
rows = [bytes(((x // 8 + y // 8) % 2) * (1 + (y >= 16) * 2) for x in range(32)) for y in range(32)]
tablero = bmp(32, 32, 8, rows, paleta)

with open(sys.argv[1] + "/colores24.bmp", "wb") as f:
    f.write(colores)
with open(sys.argv[1] + "/paleta8.bmp", "wb") as f:
    f.write(tablero)
