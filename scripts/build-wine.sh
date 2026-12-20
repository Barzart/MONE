#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Compila con MinGW las DLL de Wine que usa MONE (ntdll, kernel32...) y sus
# programas de consola (cmd.exe), y copia
# las tablas de idioma (NLS). Solo se compila la parte de Windows (PE) de
# Wine: la parte de Linux no hace falta, porque en MONE su trabajo lo hace el
# kernel.
#
#   scripts/build-wine.sh <versión de Wine> <carpeta de salida>
#
# Las fuentes se descargan en build/wine-src (o en $WINE_SRC si ya están).
set -eu

version="$1"
out="$2"
here="$(cd "$(dirname "$0")/.." && pwd)"
src="${WINE_SRC:-$here/build/wine-src/src}"
obj="${WINE_OBJ:-$here/build/wine-src/obj}"

dlls="ntdll kernelbase kernel32 msvcrt ucrtbase apisetschema advapi32 sechost cryptbase"
programs="cmd notepad"
nls="locale l_intl sortdefault c_437 c_850 c_1252 c_20127 normnfc normnfd normnfkc normnfkd normidna"

# Commit exacto de cada versión: si alguien moviera la etiqueta en el
# servidor, la compilación se detiene en lugar de usar código desconocido.
case "$version" in
    11.0) expected=db11d0fe6a169c457e23d007e20404643d067aa8 ;;
    *) echo "build-wine.sh: falta el commit esperado de Wine $version" >&2; exit 1 ;;
esac

if [ ! -f "$src/configure" ]; then
    mkdir -p "$(dirname "$src")"
    git clone --depth 1 --branch "wine-$version" https://github.com/wine-mirror/wine.git "$src"
fi
actual="$(git -C "$src" rev-parse HEAD)"
if [ "$actual" != "$expected" ]; then
    echo "build-wine.sh: el código de Wine ($actual) no es el esperado ($expected)" >&2
    exit 1
fi

# Arreglos pequeños a programas de Wine (scripts/wine-parches/*.patch): cada
# uno corrige un error de Wine que también afecta a MONE. Se aplican una vez.
for parche in "$here"/scripts/wine-parches/*.patch; do
    [ -f "$parche" ] || continue
    if git -C "$src" apply --check "$parche" 2>/dev/null; then
        git -C "$src" apply "$parche"
    elif ! git -C "$src" apply -R --check "$parche" 2>/dev/null; then
        echo "build-wine.sh: no se pudo aplicar $parche" >&2
        exit 1
    fi
done

mkdir -p "$obj"
if [ ! -f "$obj/Makefile" ]; then
    (cd "$obj" && "$src/configure" --enable-archs=x86_64 --disable-tests \
        --without-x --without-freetype --without-gnutls --without-alsa --without-pulse \
        --without-dbus --without-cups --without-sane --without-gstreamer --without-wayland \
        --without-vulkan --without-opengl --without-pcap --without-usb --without-udev \
        --without-unwind --without-krb5 --without-netapi --without-v4l2 --without-gphoto \
        --without-sdl --without-osmesa --without-oss --without-capi --without-inotify \
        --without-fontconfig)
fi

targets=""
for d in $dlls; do
    targets="$targets dlls/$d/x86_64-windows/$d.dll"
done
for p in $programs; do
    targets="$targets programs/$p/x86_64-windows/$p.exe"
done
make -C "$obj" -j"$(nproc)" $targets

mkdir -p "$out/nls"
for d in $dlls; do
    x86_64-w64-mingw32-strip -o "$out/$d.dll" "$obj/dlls/$d/x86_64-windows/$d.dll"
done
for p in $programs; do
    x86_64-w64-mingw32-strip -o "$out/$p.exe" "$obj/programs/$p/x86_64-windows/$p.exe"
done
for n in $nls; do
    cp "$src/nls/$n.nls" "$out/nls/"
done
echo "wine-$version" > "$out/VERSION"
echo "DLL de Wine $version listas en $out"
