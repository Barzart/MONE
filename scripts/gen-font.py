#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Saca la letra de 8x16 puntos (página de códigos 437) que trae flanterm y la
escribe como un archivo C para el escritorio de MONE. La letra es de flanterm
(BSD-2-Clause, Copyright (C) 2022-2026 Mintsuki and contributors); así no se
copia en el repositorio.

    scripts/gen-font.py <fb.c de flanterm> <salida.c>
"""
import re
import sys

src = open(sys.argv[1], encoding="utf-8").read()
m = re.search(r"static const uint8_t builtin_font\[\] = \{(.*?)\};", src, re.S)
if m is None:
    sys.exit("gen-font.py: no se encontro builtin_font en " + sys.argv[1])
values = [int(v, 16) for v in re.findall(r"0x[0-9a-fA-F]{2}", m.group(1))]
if len(values) != 256 * 16:
    sys.exit("gen-font.py: se esperaban 4096 bytes y hay %d" % len(values))
lines = ["/* Generado por scripts/gen-font.py a partir de flanterm (BSD-2-Clause,",
         " * Copyright (C) 2022-2026 Mintsuki and contributors). No editar. */",
         "#include <stdint.h>",
         "const uint8_t gfx_font8x16[256 * 16] = {"]
for i in range(0, len(values), 16):
    lines.append("    " + ", ".join("0x%02x" % v for v in values[i:i + 16]) + ",")
lines.append("};")
open(sys.argv[2], "w", encoding="utf-8").write("\n".join(lines) + "\n")
