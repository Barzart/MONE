#!/bin/sh
# Arranca la ISO de MONE en QEMU con BIOS y con UEFI, sin ventana,
# y comprueba que el kernel escribe "Hola, MONE" en el puerto serie.
# Uso: scripts/test-boot.sh <ruta-iso> <ruta-ovmf>
set -u

ISO="$1"
OVMF="$2"
TIMEOUT="${TIMEOUT:-30}"
fallos=0

probar() {
    nombre="$1"
    shift
    log="build/serial-$nombre.log"
    rm -f "$log"
    timeout "$TIMEOUT" qemu-system-x86_64 -M q35 -m 512M -cdrom "$ISO" \
        -display none -serial "file:$log" -no-reboot "$@" &
    pid=$!
    # Esperar a que aparezca el mensaje final o se acabe el tiempo.
    i=0
    while [ "$i" -lt "$TIMEOUT" ]; do
        if grep -q "MONE: arranque completo" "$log" 2>/dev/null; then
            break
        fi
        sleep 1
        i=$((i + 1))
    done
    kill "$pid" 2>/dev/null
    wait "$pid" 2>/dev/null
    if grep -q "Hola, MONE" "$log" 2>/dev/null; then
        echo "OK    $nombre"
        sed 's/^/      /' "$log"
    else
        echo "FALLO $nombre (no apareció \"Hola, MONE\" en $TIMEOUT s)"
        fallos=$((fallos + 1))
    fi
}

probar bios
probar uefi -bios "$OVMF"

exit "$fallos"
