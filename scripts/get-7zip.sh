#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Descarga 7-Zip de consola para Windows de 64 bits (7za.exe), un programa
# real de Windows con el que se prueba MONE. Se baja el paquete oficial de
# GitHub, se comprueba su huella SHA-256 y se saca 7za.exe y su licencia.
#
#   scripts/get-7zip.sh <versión> <carpeta de salida>
#
# Necesita 7z (paquete 7zip o p7zip-full) para abrir el paquete.
set -eu

version="$1"
out="$2"

case "$version" in
    26.00) sha256=1cc38a9e3777ce0e4bbf84475672888a581d400633b0448fd973a7a6aa56cfdc ;;
    *) echo "get-7zip.sh: falta la huella esperada de 7-Zip $version" >&2; exit 1 ;;
esac

short="$(echo "$version" | tr -d .)"
pkg="$out/7z$short-extra.7z"
mkdir -p "$out"
if [ ! -f "$pkg" ]; then
    curl -sSfL -o "$pkg.tmp" "https://github.com/ip7z/7zip/releases/download/$version/7z$short-extra.7z"
    mv "$pkg.tmp" "$pkg"
fi
if ! echo "$sha256  $pkg" | sha256sum -c --status; then
    echo "get-7zip.sh: el paquete $pkg no tiene la huella esperada" >&2
    rm -f "$pkg"
    exit 1
fi

seven=""
for c in 7zz 7z 7za; do
    if command -v "$c" >/dev/null 2>&1; then seven="$c"; break; fi
done
if [ -z "$seven" ]; then
    echo "get-7zip.sh: hace falta 7z para abrir el paquete (instala 7zip o p7zip-full)" >&2
    exit 1
fi
rm -rf "$out/x"
"$seven" e -y -o"$out/x" "$pkg" x64/7za.exe License.txt >/dev/null
mv "$out/x/7za.exe" "$out/7za.exe"
mv "$out/x/License.txt" "$out/7za-licencia.txt"
rmdir "$out/x"
echo "$version" > "$out/VERSION"
echo "7-Zip $version listo en $out"
