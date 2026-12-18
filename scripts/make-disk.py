#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Crea una imagen de disco de prueba con una partición FAT32.

Uso: make-disk.py <imagen> <mbr|gpt> <archivo-local>=<ruta-en-disco> ...

La tabla de particiones se escribe aquí mismo (MBR o GPT con su MBR
protector); el sistema de archivos lo crean mformat y mcopy (mtools).
"""
import os
import struct
import subprocess
import sys
import uuid
import zlib

SIZE_MB = 64
SECTOR = 512
FIRST_LBA = 2048  # La partición empieza en 1 MiB, como hacen los instaladores.


def write_mbr(f, total, gpt):
    mbr = bytearray(SECTOR)
    if gpt:
        # MBR protector: una sola entrada de tipo 0xEE que cubre todo el disco.
        entry = struct.pack("<BBBBBBBBII", 0, 0, 2, 0, 0xEE, 0xFF, 0xFF, 0xFF, 1, min(total - 1, 0xFFFFFFFF))
    else:
        last = total - 1
        entry = struct.pack("<BBBBBBBBII", 0x80, 0xFE, 0xFF, 0xFF, 0x0C, 0xFE, 0xFF, 0xFF,
                            FIRST_LBA, last - FIRST_LBA + 1)
    mbr[446:462] = entry
    mbr[510:512] = b"\x55\xaa"
    f.seek(0)
    f.write(mbr)


def gpt_header(current, backup, entries_lba, last_usable, disk_guid, entries_crc):
    header = struct.pack(
        "<8sIIIIQQQQ16sQIII",
        b"EFI PART", 0x00010000, 92, 0, 0,
        current, backup, 34, last_usable,
        disk_guid, entries_lba, 128, 128, entries_crc,
    )
    crc = zlib.crc32(header) & 0xFFFFFFFF
    header = header[:16] + struct.pack("<I", crc) + header[20:]
    return header + bytes(SECTOR - len(header))


def write_gpt(f, total, part_last):
    basic_data = uuid.UUID("EBD0A0A2-B9E5-4433-87C0-68B6B72699C7").bytes_le
    name = "MONE".encode("utf-16-le")
    entry = struct.pack("<16s16sQQQ72s", basic_data, uuid.uuid4().bytes_le,
                        FIRST_LBA, part_last, 0, name + bytes(72 - len(name)))
    entries = entry + bytes(128 * 128 - len(entry))
    entries_crc = zlib.crc32(entries) & 0xFFFFFFFF
    disk_guid = uuid.uuid4().bytes_le
    last_usable = total - 34

    f.seek(2 * SECTOR)
    f.write(entries)
    f.seek(1 * SECTOR)
    f.write(gpt_header(1, total - 1, 2, last_usable, disk_guid, entries_crc))
    f.seek((total - 33) * SECTOR)
    f.write(entries)
    f.seek((total - 1) * SECTOR)
    f.write(gpt_header(total - 1, 1, total - 33, last_usable, disk_guid, entries_crc))


def main():
    if len(sys.argv) < 3 or sys.argv[2] not in ("mbr", "gpt"):
        print(__doc__)
        return 2
    image, table = sys.argv[1], sys.argv[2]
    total = SIZE_MB * 1024 * 1024 // SECTOR
    part_last = total - 34 if table == "gpt" else total - 1

    with open(image, "wb") as f:
        f.truncate(total * SECTOR)
        write_mbr(f, total, table == "gpt")
        if table == "gpt":
            write_gpt(f, total, part_last)

    target = f"{image}@@{FIRST_LBA * SECTOR}"
    sectors = part_last - FIRST_LBA + 1
    env = dict(os.environ, MTOOLS_SKIP_CHECK="1")
    subprocess.run(["mformat", "-i", target, "-F", "-v", "MONE", "-T", str(sectors),
                    "-h", "64", "-s", "32", "-H", str(FIRST_LBA), "::"], check=True, env=env)
    made = set()
    for spec in sys.argv[3:]:
        local, dest = spec.split("=", 1)
        parts = dest.strip("/").split("/")
        for i in range(1, len(parts)):
            d = "/".join(parts[:i])
            if d not in made:
                subprocess.run(["mmd", "-i", target, "::/" + d], check=True, env=env)
                made.add(d)
        subprocess.run(["mcopy", "-i", target, local, "::/" + dest.strip("/")], check=True, env=env)
    return 0


if __name__ == "__main__":
    sys.exit(main())
