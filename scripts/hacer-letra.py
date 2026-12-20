#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Convierte MONE Letra (.ttf) en letras ya dibujadas, con bordes suaves, para
# el kernel y gdi32.dll (ver kernel/src/letra.h).
# Uso: hacer-letra.py SALIDA.c NOMBRE=ARCHIVO.ttf:PUNTOS ...
#   ej.: hacer-letra.py letra.c letra_r14=fonts/MONELetra-Regular.ttf:14
import logging
import sys

from fontTools.ttLib import TTFont
from PIL import Image, ImageDraw, ImageFont


def hacer(nombre, archivo, px):
    tt = TTFont(archivo)
    cps = sorted(c for c in tt.getBestCmap() if c >= 32)
    em = tt["head"].unitsPerEm
    hhea = tt["hhea"]
    ascenso = -(-hhea.ascent * px // em)
    alto = -(-(hhea.ascent - hhea.descent + hhea.lineGap) * px // em)
    fuente = ImageFont.truetype(archivo, px)
    glifos, alfa = [], bytearray()
    for cp in cps:
        ch = chr(cp)
        avance = round(fuente.getlength(ch))
        x0, y0, x1, y1 = fuente.getbbox(ch, anchor="ls")
        w, h = max(x1 - x0, 0), max(y1 - y0, 0)
        datos = len(alfa)
        if w and h:
            img = Image.new("L", (w, h), 0)
            ImageDraw.Draw(img).text((-x0, -y0), ch, font=fuente, fill=255, anchor="ls")
            alfa += img.tobytes()
        assert -128 <= x0 < 128 and -128 <= y0 < 128 and w < 256 and h < 256 and avance < 256
        glifos.append((cp, x0, y0, w, h, avance, datos))
    negrita = 1 if "Bold" in archivo else 0
    out = [f"static const uint8_t {nombre}_alfa[{max(len(alfa), 1)}] = {{"]
    for i in range(0, len(alfa), 24):
        out.append("    " + ",".join(str(b) for b in alfa[i:i + 24]) + ",")
    out.append("};")
    out.append(f"static const struct letra_glifo {nombre}_glifos[] = {{")
    for g in glifos:
        out.append("    {%d, %d, %d, %d, %d, %d, %d}," % g)
    out.append("};")
    out.append(f"const struct letra {nombre} = {{ {px}, {ascenso}, {alto}, {negrita}, {len(glifos)}, "
               f"{nombre}_glifos, {nombre}_alfa }};")
    return "\n".join(out)


def main():
    logging.disable(logging.WARNING)  # fontTools avisa por las fechas de la letra.
    partes = ["/* Hecho por scripts/hacer-letra.py: no editar. MONE Letra, licencia SIL OFL 1.1 (fonts/OFL.txt). */",
              '#include "letra.h"']
    for arg in sys.argv[2:]:
        nombre, resto = arg.split("=", 1)
        archivo, px = resto.rsplit(":", 1)
        partes.append(hacer(nombre, archivo, int(px)))
    with open(sys.argv[1], "w") as f:
        f.write("\n".join(partes) + "\n")


main()
