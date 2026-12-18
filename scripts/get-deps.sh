#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Descarga las dependencias externas de MONE en versiones fijas.
# - Limine (cargador de arranque BIOS y UEFI), binarios oficiales.
# - limine-protocol (cabecera limine.h).
# - flanterm (terminal de texto sobre el framebuffer).
set -e

cd "$(dirname "$0")/.."
mkdir -p deps

fetch() {
    # fetch <url> <carpeta> <rama-o-commit>
    if [ ! -d "deps/$2/.git" ]; then
        git clone --quiet "$1" "deps/$2"
    fi
    git -C "deps/$2" fetch --quiet --depth 1 origin "$3"
    git -C "deps/$2" checkout --quiet FETCH_HEAD
}

fetch https://github.com/limine-bootloader/limine.git          limine          v11.4.1-binary
fetch https://github.com/limine-bootloader/limine-protocol.git limine-protocol 877c2d4c50e170575f8b8e7fbf7b8fa89b1dc157
fetch https://github.com/mintsuki/flanterm.git                 flanterm        af9ee5487a193d41a25f79adce29f8541449b8b0

make -C deps/limine --no-print-directory >/dev/null
echo "Dependencias listas en deps/"
