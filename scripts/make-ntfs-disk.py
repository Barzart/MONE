#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Crea una imagen de disco de prueba con una partición NTFS (tabla MBR).

Uso: make-ntfs-disk.py <imagen>

Necesita mkntfs y ntfs-3g (paquete ntfs-3g) y permiso de sudo para montar la
partición con FUSE y llenarla. Los archivos de prueba incluyen nombres con
acentos, una carpeta con muchos archivos (índice en árbol B con varios
niveles), un archivo fragmentado a propósito (con tantos tramos que NTFS
necesita una lista de atributos), un archivo disperso y uno vacío.
"""
import hashlib
import os
import struct
import subprocess
import sys
import tempfile
import zlib

SIZE_MB = 64
SECTOR = 512
FIRST_LBA = 2048
FRAGMENTED_SIZE = 6 * 1024 * 1024 + 77
BIG_SIZE = 5 * 1024 * 1024 + 123


def pattern(seed, size):
    """Contenido reproducible para comprobar después con una suma CRC32."""
    out = bytearray()
    n = 0
    while len(out) < size:
        out += hashlib.sha256(b"%d-%d" % (seed, n)).digest()
        n += 1
    return bytes(out[:size])


def fill(root):
    os.makedirs(os.path.join(root, "Archivos de programa", "Prueba"))
    with open(os.path.join(root, "Archivos de programa", "Prueba", "léeme.txt"), "w", encoding="utf-8") as f:
        f.write("Hola desde NTFS. Ñandú, pingüino y acentos: áéíóú.\n")
    with open(os.path.join(root, "vacío.txt"), "w"):
        pass
    many = os.path.join(root, "muchos")
    os.makedirs(many)
    for i in range(400):
        with open(os.path.join(many, "archivo-%03d.txt" % i), "w") as f:
            f.write("Soy el archivo %d.\n" % i)
    with open(os.path.join(root, "grande.bin"), "wb") as f:
        f.write(pattern(3, BIG_SIZE))
    # Llenar el disco de archivos de 4 KiB y borrar uno de cada dos: el
    # siguiente archivo grande queda en cientos de huecos (muy fragmentado),
    # tantos que su lista de tramos no cabe en un registro y NTFS usa una
    # lista de atributos.
    filler = os.path.join(root, "relleno")
    os.makedirs(filler)
    block = bytes(4096)
    count = 0
    try:
        while True:
            with open(os.path.join(filler, "r%05d" % count), "wb") as f:
                f.write(block)
            count += 1
    except OSError:
        pass
    for i in range(0, count, 2):
        os.remove(os.path.join(filler, "r%05d" % i))
    with open(os.path.join(root, "fragmentado.bin"), "wb") as f:
        f.write(pattern(1, FRAGMENTED_SIZE))
    # Disperso: 2 MiB de los que solo se escriben los últimos bytes.
    with open(os.path.join(root, "disperso.bin"), "wb") as f:
        f.truncate(2 * 1024 * 1024 - 4)
        f.seek(2 * 1024 * 1024 - 4)
        f.write(b"FIN\n")


def main():
    if len(sys.argv) == 2 and sys.argv[1] == "--sumas":
        # CRC32 esperados, para scripts/test-boot.sh.
        print("%08x %08x" % (zlib.crc32(pattern(1, FRAGMENTED_SIZE)), zlib.crc32(pattern(3, BIG_SIZE))))
        return 0
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    image = sys.argv[1]
    total = SIZE_MB * 1024 * 1024 // SECTOR
    sectors = total - FIRST_LBA
    with tempfile.TemporaryDirectory() as tmp:
        part = os.path.join(tmp, "particion.img")
        mnt = os.path.join(tmp, "montaje")
        os.mkdir(mnt)
        with open(part, "wb") as f:
            f.truncate(sectors * SECTOR)
        subprocess.run(["mkntfs", "-F", "-Q", "-q", "-L", "WINDOWS", "-p", str(FIRST_LBA),
                        "-H", "64", "-S", "32", part], check=True)
        subprocess.run(["sudo", "ntfs-3g", "-o", "uid=%d,gid=%d" % (os.getuid(), os.getgid()), part, mnt],
                       check=True)
        try:
            fill(mnt)
        finally:
            subprocess.run(["sudo", "umount", mnt], check=True)
        with open(part, "rb") as f:
            data = f.read()

    mbr = bytearray(SECTOR)
    mbr[446:462] = struct.pack("<BBBBBBBBII", 0x80, 0xFE, 0xFF, 0xFF, 0x07, 0xFE, 0xFF, 0xFF,
                               FIRST_LBA, sectors)
    mbr[510:512] = b"\x55\xaa"
    with open(image, "wb") as f:
        f.truncate(total * SECTOR)
        f.write(mbr)
        f.seek(FIRST_LBA * SECTOR)
        f.write(data)
    return 0


if __name__ == "__main__":
    sys.exit(main())
