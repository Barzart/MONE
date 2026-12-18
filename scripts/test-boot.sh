#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Arranca la ISO de MONE en QEMU sin ventana con varias configuraciones y
# comprueba, leyendo el puerto serie, que:
#   1. el kernel completa el arranque ("MONE: arranque completo"), lo que
#      incluye ejecutar 5 programas a la vez, uno de ellos con un fallo que
#      MONE debe aislar,
#   2. no hay ningún pánico,
#   3. el teclado funciona con la distribución latinoamericana (ñ, tilde y
#      AltGr): se teclea "eco año café a@b" a través del monitor de QEMU,
#   4. la consola lanza un programa y espera a que termine ("esperar hola"),
#   5. con disco: se monta la partición FAT32, se lee un archivo de texto con
#      acentos, se lista una carpeta y se ejecuta un programa que solo existe
#      en el disco.
# Uso: scripts/test-boot.sh <ruta-iso> <ruta-ovmf>
set -u

ISO="$1"
OVMF="$2"
TIMEOUT="${TIMEOUT:-40}"
fallos=0
mkdir -p build

esperar() {
    # esperar <archivo> <texto>: espera hasta TIMEOUT segundos a que aparezca el texto.
    i=0
    while [ "$i" -lt "$TIMEOUT" ]; do
        if grep -q "$2" "$1" 2>/dev/null; then
            return 0
        fi
        if grep -q "PANICO" "$1" 2>/dev/null; then
            return 1
        fi
        sleep 1
        i=$((i + 1))
    done
    return 1
}

teclear() {
    # teclear <socket> <texto>: escribe el texto y pulsa Intro, con la
    # distribución latinoamericana, a través del monitor de QEMU.
    python3 - "$1" "$2" <<'PY'
import socket, sys, time
teclas = {" ": "spc", "/": "shift-7", ".": "dot", "ñ": "semicolon", "@": "alt_r-q",
          "-": "slash", "_": "shift-slash"}
acentos = {"á": "a", "é": "e", "í": "i", "ó": "o", "ú": "u"}
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
time.sleep(0.3)
s.recv(4096)
def tecla(k):
    s.sendall(("sendkey %s\n" % k).encode())
    time.sleep(0.12)
for c in sys.argv[2]:
    if c in acentos:
        tecla("bracket_left")   # Tecla muerta de tilde.
        tecla(acentos[c])
    else:
        tecla(teclas.get(c, c))
tecla("ret")
time.sleep(0.3)
s.close()
PY
}

probar() {
    # probar <nombre> <imagen-de-disco o "-"> <argumentos de QEMU...>
    nombre="$1"
    disco="$2"
    shift 2
    log="build/serial-$nombre.log"
    sock="build/monitor-$nombre.sock"
    rm -f "$log" "$sock"
    if [ "$disco" != "-" ]; then
        set -- "$@" -drive "file=$disco,format=raw,if=none,id=disco,snapshot=on" \
            -device ide-hd,drive=disco,bus=ide.0
    fi
    timeout "$((TIMEOUT * 3))" qemu-system-x86_64 -M q35 -boot d -cdrom "$ISO" \
        -display none -serial "file:$log" -monitor "unix:$sock,server,nowait" \
        -no-reboot "$@" 2>/dev/null &
    pid=$!

    resultado="OK"
    if ! esperar "$log" "MONE: arranque completo"; then
        resultado="FALLO (no completo el arranque)"
    fi
    if [ "$resultado" = "OK" ]; then
        teclear "$sock" "eco año café a@b"
        esperar "$log" "Eco: año café a@b" || resultado="FALLO (el teclado no respondio)"
    fi
    if [ "$resultado" = "OK" ]; then
        teclear "$sock" "esperar hola"
        esperar "$log" "(hola) termino con codigo 0" || resultado="FALLO (no ejecuto un programa incluido)"
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        esperar "$log" "Archivos: FAT32 'MONE'" || resultado="FALLO (no monto el disco)"
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        teclear "$sock" "leer /leeme.txt"
        esperar "$log" "ñandú, pingüino, ¿qué tal?" || resultado="FALLO (no leyo el archivo)"
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        teclear "$sock" "dir /documentos"
        esperar "$log" "plan de MONE.md" || resultado="FALLO (no listo la carpeta)"
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        teclear "$sock" "esperar saludo"
        esperar "$log" "(saludo) termino con codigo 7" || resultado="FALLO (no ejecuto el programa del disco)"
    fi

    kill "$pid" 2>/dev/null
    wait "$pid" 2>/dev/null
    echo "$resultado  $nombre"
    sed 's/^/      /' "$log" | tr -d '\033' | grep -v "^      \[" || true
    if [ "$resultado" != "OK" ]; then
        fallos=$((fallos + 1))
    fi
}

probar bios-mbr build/disco-mbr.img -m 512M
probar uefi-gpt build/disco-gpt.img -m 512M -bios "$OVMF"
probar bios-4cpu-4g-gpt build/disco-gpt.img -m 4G -smp 4
probar bios-sin-disco - -m 512M

exit "$fallos"
