#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Descarga 7-Zip para Windows de 64 bits, un programa real de Windows con el
# que se prueba MONE: 7za.exe (de consola) y el Administrador de archivos de
# 7-Zip (7zFM.exe, con ventanas) con su 7z.dll y su traducción al español.
# Se bajan los paquetes oficiales de GitHub, se comprueba su huella SHA-256 y
# se sacan solo esos archivos y la licencia.
#
#   scripts/get-7zip.sh <versión> <carpeta de salida>
#
# Necesita 7z (paquete 7zip o p7zip-full) para abrir el paquete.
set -eu

version="$1"
out="$2"

case "$version" in
    26.00)
        sha256=1cc38a9e3777ce0e4bbf84475672888a581d400633b0448fd973a7a6aa56cfdc
        sha256_fm=6fe18d5b3080e39678cabfa6cef12cfb25086377389b803a36a3c43236a8a82c ;;
    *) echo "get-7zip.sh: falta la huella esperada de 7-Zip $version" >&2; exit 1 ;;
esac

short="$(echo "$version" | tr -d .)"
mkdir -p "$out"

bajar() {
    # bajar <archivo> <huella>: baja un paquete oficial y comprueba su huella.
    if [ ! -f "$out/$1" ]; then
        curl -sSfL -o "$out/$1.tmp" "https://github.com/ip7z/7zip/releases/download/$version/$1"
        mv "$out/$1.tmp" "$out/$1"
    fi
    if ! echo "$2  $out/$1" | sha256sum -c --status; then
        echo "get-7zip.sh: el paquete $out/$1 no tiene la huella esperada" >&2
        rm -f "$out/$1"
        exit 1
    fi
}
pkg="$out/7z$short-extra.7z"
bajar "7z$short-extra.7z" "$sha256"
# El instalador de 7-Zip (7z...-x64.exe) es un archivo que 7z sabe abrir.
pkg_fm="$out/7z$short-x64.exe"
bajar "7z$short-x64.exe" "$sha256_fm"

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
"$seven" e -y -o"$out/x" "$pkg_fm" 7zFM.exe 7z.dll Lang/es.txt >/dev/null
mkdir -p "$out/fm/Lang"
mv "$out/x/7zFM.exe" "$out/x/7z.dll" "$out/fm/"
mv "$out/x/es.txt" "$out/fm/Lang/"
rmdir "$out/x"
echo "$version" > "$out/VERSION"
echo "7-Zip $version listo en $out"
