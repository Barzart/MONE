#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Arranca la ISO de MONE en QEMU sin ventana con varias configuraciones y
# comprueba, leyendo el puerto serie, que:
#   1. el kernel completa el arranque ("MONE: arranque completo"), lo que
#      incluye ejecutar 5 programas a la vez, uno de ellos con un fallo que
#      MONE debe aislar,
#   2. no hay ningún pánico,
#   3. el teclado funciona con la distribución latinoamericana: se teclea
#      "eco año café a@b" + Intro a través del monitor de QEMU (ñ, tecla
#      muerta de tilde y AltGr) y la consola responde "Eco: año café a@b",
#   4. la consola lanza un programa y espera a que termine ("esperar hola").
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
    # teclear <socket> <teclas...>: envía teclas por el monitor de QEMU.
    python3 - "$@" <<'PY'
import socket, sys, time
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
time.sleep(0.3)
s.recv(4096)
for key in sys.argv[2:]:
    s.sendall(("sendkey %s\n" % key).encode())
    time.sleep(0.15)
time.sleep(0.3)
s.close()
PY
}

probar() {
    nombre="$1"
    shift
    log="build/serial-$nombre.log"
    sock="build/monitor-$nombre.sock"
    rm -f "$log" "$sock"
    timeout "$((TIMEOUT * 2))" qemu-system-x86_64 -M q35 -cdrom "$ISO" \
        -display none -serial "file:$log" -monitor "unix:$sock,server,nowait" \
        -no-reboot "$@" 2>/dev/null &
    pid=$!

    resultado="OK"
    if ! esperar "$log" "MONE: arranque completo"; then
        resultado="FALLO (no completo el arranque)"
    else
        # En la distribución latinoamericana: ";" de EE. UU. = ñ, "[" = tilde,
        # AltGr + q = @.
        teclear "$sock" e c o spc a semicolon o spc c a f bracket_left e spc a alt_r-q b ret
        if ! esperar "$log" "Eco: año café a@b"; then
            resultado="FALLO (el teclado no respondio)"
        else
            teclear "$sock" e s p e r a r spc h o l a ret
            if ! esperar "$log" "(hola) termino con codigo 0"; then
                resultado="FALLO (la consola no ejecuto el programa)"
            fi
        fi
    fi

    kill "$pid" 2>/dev/null
    wait "$pid" 2>/dev/null
    echo "$resultado  $nombre"
    sed 's/^/      /' "$log" | tr -d '\033' | grep -v "^      \[" || true
    if [ "$resultado" != "OK" ]; then
        fallos=$((fallos + 1))
    fi
}

probar bios -m 512M
probar uefi -m 512M -bios "$OVMF"
probar bios-4cpu-4g -m 4G -smp 4

exit "$fallos"
