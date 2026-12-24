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
#      en el disco,
#   6. con disco: corren programas de Windows (.exe) con las DLL de Wine
#      (kernel32, msvcrt, advapi32), incluido un "hola mundo" con printf y
#      archivos, un programa con varios hilos, otro que usa el registro y
#      otro que abre programas hijos (CreateProcess), y programas reales de
#      consola: cmd.exe de Wine y 7-Zip (comprimir y extraer),
#   6b. seguridad (etapa 7b): ningún programa ni la consola puede cambiar
#      /sistema, y las direcciones cambian en cada ejecución (ASLR); se crea
#      el primer usuario, otro usuario normal no puede tocar lo ajeno y una
#      contraseña equivocada no entra; una app aislada solo toca lo suyo,
#   6c. la red (cable): la tarjeta (Intel e1000 o e1000e, virtio-net o
#      Realtek RTL8139, una distinta en cada configuración) recibe una
#      dirección por DHCP del "enrutador" de QEMU, "ping 10.0.2.2" contesta
#      y se descarga por HTTP (TCP) de scripts/servidor-http.py, también 1 MiB;
#      un programa de Windows (internet.exe) descarga con Winsock y, aislado,
#      no tiene red; HTTPS (TLS 1.3) contra scripts/servidor-https.py, que
#      también prueba certificados malos y un servidor TLS 1.2; udp.exe usa
#      UDP contra un eco (scripts/eco-udp.py); web.exe baja por HTTP y HTTPS
#      con WinHTTP y WinINet (y los certificados malos se rechazan), y
#      un programa bloqueado con "cortafuegos" no tiene red hasta permitirlo,
#      y el comando "wifi" avisa que no hay tarjeta wifi;
#      con RED_HOSTIL, un enrutador falso (scripts/red-hostil.py) le manda
#      paquetes rotos y engañosos y MONE debe aguantarlos,
#   7. el escritorio: se abre, se arrastra una ventana con el mouse, un clic
#      trae la consola al frente, un programa de Windows abre su ventana
#      (se escribe en ella y se aprietan sus botones), otro con menú,
#      cuadro de diálogo e imágenes cambia de tamaño, se agranda y se
#      cierra, el Bloc de notas de Wine escribe, copia, pega y guarda un
#      archivo, el Administrador de archivos de 7-Zip abre un .7z y lo
#      extrae con su cuadro "Copiar", y se vuelve a la pantalla de texto.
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

esperar_n() {
    # esperar_n <archivo> <texto> <n>: como esperar, hasta que el texto salga n veces.
    i=0
    while [ "$i" -lt "$TIMEOUT" ]; do
        if [ "$(grep -c "$2" "$1" 2>/dev/null)" -ge "$3" ]; then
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

monitor() {
    # monitor <socket> <orden>...: manda órdenes al monitor de QEMU (por
    # ejemplo, mover el mouse), con una pausa entre cada una.
    python3 - "$@" <<'PY'
import socket, sys, time
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
time.sleep(0.3)
s.recv(4096)
def mandar(orden):
    s.sendall((orden + "\n").encode())
    time.sleep(0.05)
    try:
        s.recv(4096)
    except BlockingIOError:
        pass
s.setblocking(False)
for orden in sys.argv[2:]:
    partes = orden.split()
    if partes[0] == "mouse_move":
        # QEMU guarda poco movimiento por evento: mover en pasos cortos.
        dx, dy = int(partes[1]), int(partes[2])
        while dx or dy:
            px = max(-60, min(60, dx)); py = max(-60, min(60, dy))
            mandar("mouse_move %d %d" % (px, py))
            dx -= px; dy -= py
    else:
        mandar(orden)
    time.sleep(0.2)
s.close()
PY
}

teclear() {
    # teclear <socket> <texto>: escribe el texto y pulsa Intro, con la
    # distribución latinoamericana, a través del monitor de QEMU.
    python3 - "$1" "$2" <<'PY'
import socket, sys, time
teclas = {" ": "spc", "/": "shift-7", ".": "dot", "ñ": "semicolon", "@": "alt_r-q",
          "-": "slash", "_": "shift-slash", '"': "shift-2", ",": "comma", ":": "shift-dot",
          "\\": "alt_r-minus", ">": "shift-less", "<": "less", "%": "shift-5", "|": "grave_accent",
          "=": "shift-0", "(": "shift-8", ")": "shift-9", "&": "shift-6", "*": "shift-bracket_right"}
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
    elif "A" <= c <= "Z":
        tecla("shift-" + c.lower())
    else:
        tecla(teclas.get(c, c))
tecla("ret")
time.sleep(0.3)
s.close()
PY
}

probar() {
    # probar <nombre> <disco> <argumentos de QEMU...>
    # <disco> es "-" (sin disco), una imagen FAT (SATA) o "nvme:<imagen>".
    # Si la variable NTFS tiene una imagen, se conecta como segundo disco SATA.
    # Se trabaja sobre una copia del disco FAT: al final se revisa con fsck.fat.
    nombre="$1"
    disco="$2"
    shift 2
    # SOLO=<nombre> prueba solo esa configuración (útil al depurar).
    if [ -n "${SOLO:-}" ] && [ "$SOLO" != "$nombre" ]; then
        return 0
    fi
    log="build/serial-$nombre.log"
    sock="build/monitor-$nombre.sock"
    copia="build/prueba-$nombre.img"
    rm -f "$log" "$sock" "$copia"
    if [ "$disco" != "-" ]; then
        cp "${disco#nvme:}" "$copia"
        if [ "${disco#nvme:}" != "$disco" ]; then
            set -- "$@" -drive "file=$copia,format=raw,if=none,id=disco" -device nvme,serial=MONE0001,drive=disco
        else
            set -- "$@" -drive "file=$copia,format=raw,if=none,id=disco" -device ide-hd,drive=disco,bus=ide.0
        fi
    fi
    if [ -n "${NTFS:-}" ]; then
        set -- "$@" -drive "file=$NTFS,format=raw,if=none,id=ntfs,snapshot=on" -device ide-hd,drive=ntfs,bus=ide.1
    fi
    if [ -n "${RED_HOSTIL:-}" ]; then
        # Cable falso hacia scripts/red-hostil.py: cada trama va en un datagrama UDP.
        hostil="build/red-hostil-$nombre.txt"
        rm -f "$hostil"
        python3 scripts/red-hostil.py 20770 20771 "$hostil" &
        set -- "$@" -netdev dgram,id=hostil,local.type=inet,local.host=127.0.0.1,local.port=20771,remote.type=inet,remote.host=127.0.0.1,remote.port=20770 \
            -device e1000,netdev=hostil
    fi
    timeout "$((TIMEOUT * 12))" qemu-system-x86_64 -M q35 -boot d -cdrom "$ISO" \
        -display none -serial "file:$log" -monitor "unix:$sock,server,nowait" \
        -no-reboot "$@" 2>/dev/null &
    pid=$!

    resultado="OK"
    if ! esperar "$log" "MONE: arranque completo"; then
        resultado="FALLO (no completo el arranque)"
    fi
    # Etapa 7b: la primera vez se crea el usuario administrador; sin disco
    # se entra como invitado.
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        esperar "$log" "Crea tu usuario" || resultado="FALLO (no pidio crear el primer usuario)"
        teclear "$sock" "arturo"
        teclear "$sock" "Camaron26"
        teclear "$sock" "Camaron26"
        esperar "$log" "Sesion iniciada: arturo (administrador)" || resultado="FALLO (no creo el primer usuario)"
    elif [ "$resultado" = "OK" ]; then
        esperar "$log" "sesion de invitado" || resultado="FALLO (sin disco no entro como invitado)"
    fi
    if [ "$resultado" = "OK" ]; then
        teclear "$sock" "eco año café a@b"
        esperar "$log" "Eco: año café a@b" || resultado="FALLO (el teclado no respondio)"
    fi
    if [ "$resultado" = "OK" ]; then
        teclear "$sock" "esperar hola"
        esperar "$log" "(hola) termino con codigo 0" || resultado="FALLO (no ejecuto un programa incluido)"
    fi
    case "${RED_HOSTIL:-} $* " in
    " "*" -nic user"*)
        if [ "$resultado" = "OK" ]; then
            esperar "$log" "red0 conectada: IP 10.0.2.15/24, puerta de enlace 10.0.2.2" || resultado="FALLO (la red no obtuvo direccion por DHCP)"
        fi
        if [ "$resultado" = "OK" ]; then
            teclear "$sock" "ping 10.0.2.2"
            esperar "$log" "Ping a 10.0.2.2: 4 enviados, 4 recibidos" || resultado="FALLO (ping a la puerta de enlace)"
            teclear "$sock" "red"
            esperar "$log" "DNS 10.0.2.3" || resultado="FALLO (comando red)"
        fi
        if [ "$resultado" = "OK" ]; then
            # TCP: descargas del servidor de prueba (scripts/servidor-http.py).
            teclear "$sock" "descargar http://10.0.2.100/hola.txt"
            esperar "$log" "Hola desde el servidor de prueba. Ñandú y camarón." || resultado="FALLO (descarga por HTTP)"
            teclear "$sock" "descargar http://10.0.2.100/mover"
            esperar "$log" "La pagina se movio (301) a: http://10.0.2.100/hola.txt" || resultado="FALLO (redireccion HTTP)"
        fi
        if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
            teclear "$sock" "descargar http://10.0.2.100/grande.bin /usuarios/arturo/grande.bin"
            esperar "$log" "Descargado: /usuarios/arturo/grande.bin (1048576 bytes)" || resultado="FALLO (descarga de 1 MiB)"
            teclear "$sock" "suma /usuarios/arturo/grande.bin"
            esperar "$log" "CRC32 $SUMA_GRANDE" || resultado="FALLO (la descarga de 1 MiB llego cambiada)"
        fi
        if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
            # HTTPS (TLS 1.3) contra scripts/servidor-https.py, con las
            # autoridades de prueba de /sistema/certificados/pruebas.der.
            teclear "$sock" "descargar https://10.0.2.101/hola.txt"
            esperar "$log" "Conexion segura: TLS 1.3, ChaCha20-Poly1305" || resultado="FALLO (HTTPS con ChaCha20 y certificado ECDSA)"
            esperar_n "$log" "Hola desde el servidor de prueba. Ñandú y camarón." 2 || resultado="FALLO (HTTPS no descargo hola.txt)"
            teclear "$sock" "descargar https://10.0.2.101:444/hola.txt"
            esperar "$log" "Conexion segura: TLS 1.3, AES-128-GCM" || resultado="FALLO (HTTPS con AES-GCM y certificado RSA)"
            esperar_n "$log" "Hola desde el servidor de prueba. Ñandú y camarón." 3 || resultado="FALLO (HTTPS con AES no descargo hola.txt)"
            teclear "$sock" "descargar https://10.0.2.101/grande.bin /usuarios/arturo/segura.bin"
            esperar "$log" "Descargado: /usuarios/arturo/segura.bin (1048576 bytes)" || resultado="FALLO (descarga de 1 MiB por HTTPS)"
            teclear "$sock" "suma /usuarios/arturo/segura.bin"
            esperar_n "$log" "CRC32 $SUMA_GRANDE" 2 || resultado="FALLO (la descarga segura de 1 MiB llego cambiada)"
            # Certificados malos: no se descarga nada.
            teclear "$sock" "descargar https://10.0.2.101:445/hola.txt"
            esperar "$log" "el certificado del servidor esta vencido" || resultado="FALLO (HTTPS acepto un certificado vencido)"
            teclear "$sock" "descargar https://10.0.2.101:446/hola.txt"
            esperar "$log" "el certificado es de otro sitio" || resultado="FALLO (HTTPS acepto un certificado de otro sitio)"
            teclear "$sock" "descargar https://10.0.2.101:447/hola.txt"
            esperar "$log" "no lo firmo ninguna autoridad de confianza" || resultado="FALLO (HTTPS acepto una autoridad desconocida)"
            teclear "$sock" "descargar https://10.0.2.101:448/hola.txt"
            esperar "$log" "no tenia permiso para firmar" || resultado="FALLO (HTTPS acepto un certificado firmado por quien no es autoridad)"
            teclear "$sock" "descargar https://10.0.2.101:449/hola.txt"
            esperar "$log" "solo habla TLS 1.2" || resultado="FALLO (HTTPS con un servidor TLS 1.2)"
            if [ "$(grep -ac "Hola desde el servidor de prueba" "$log")" -gt 3 ]; then
                resultado="FALLO (se descargo algo con un certificado malo)"
            fi
        fi
        if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
            # Winsock: un programa de Windows descarga con ws2_32.dll; aislado no tiene red.
            teclear "$sock" "esperar internet.exe"
            esperar "$log" "Internet: todo correcto" || resultado="FALLO (Winsock: internet.exe no descargo)"
            esperar "$log" "(internet) termino con codigo 0" || resultado="FALLO (internet.exe no termino bien)"
            teclear "$sock" "aislado internet.exe"
            esperar "$log" "(internet) termino con codigo 9" || resultado="FALLO (una app aislada pudo usar la red)"
        fi
        if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
            # UDP con Winsock contra scripts/eco-udp.py (10.0.2.2 es el anfitrión).
            teclear "$sock" "esperar udp.exe"
            esperar "$log" "UDP: todo correcto" || resultado="FALLO (Winsock: UDP no funciono)"
            esperar "$log" "(udp) termino con codigo 0" || resultado="FALLO (udp.exe no termino bien)"
        fi
        if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
            # WinHTTP y WinINet: HTTPS (el kernel cifra y revisa el certificado),
            # redirecciones, trozos, descargas cortadas y certificados malos.
            teclear "$sock" "esperar web.exe"
            esperar "$log" "WinHTTP: todo correcto" || resultado="FALLO (WinHTTP: $(grep -a "Web: FALLO" "$log" | tail -1))"
            esperar "$log" "Web: todo correcto" || resultado="FALLO (WinINet: $(grep -a "Web: FALLO" "$log" | tail -1))"
            esperar "$log" "(web) termino con codigo 0" || resultado="FALLO (web.exe no termino bien)"
        fi
        if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
            # Cortafuegos: un programa bloqueado (y sus hijos) no tiene red.
            teclear "$sock" "cortafuegos bloquear internet"
            esperar "$log" "'internet' ya no puede usar la red." || resultado="FALLO (cortafuegos bloquear)"
            teclear "$sock" "esperar internet.exe"
            esperar_n "$log" "(internet) termino con codigo 9" 2 || resultado="FALLO (un programa bloqueado en el cortafuegos uso la red)"
            teclear "$sock" "cortafuegos permitir internet"
            esperar "$log" "'internet' puede usar la red otra vez." || resultado="FALLO (cortafuegos permitir)"
            teclear "$sock" "esperar internet.exe"
            esperar_n "$log" "(internet) termino con codigo 0" 2 || resultado="FALLO (internet.exe no volvio a tener red)"
        fi
        if [ "$resultado" = "OK" ]; then
            # QEMU no imita wifi: el comando lo dice claro y no hay redes guardadas.
            teclear "$sock" "wifi"
            esperar "$log" "No hay ninguna tarjeta wifi que MONE sepa manejar." || resultado="FALLO (wifi sin tarjeta)"
            teclear "$sock" "wifi guardadas"
            esperar "$log" "No hay redes guardadas." || resultado="FALLO (wifi guardadas)"
        fi
        ;;
    " "*" -nic none"*)
        if [ "$resultado" = "OK" ]; then
            esperar "$log" "no se encontro ninguna tarjeta de red" || resultado="FALLO (sin tarjeta de red)"
        fi
        ;;
    esac
    if [ "$resultado" = "OK" ] && [ -n "${RED_HOSTIL:-}" ]; then
        esperar "$log" "red0 conectada: IP 192.168.77.50/24" || resultado="FALLO (la red hostil engano al DHCP)"
        sleep 3
        # DNS: prueba.mone debe ser 192.168.77.1 pese a las respuestas falsas.
        teclear "$sock" "ping prueba.mone"
        esperar "$log" "Ping a 192.168.77.1: 4 enviados, 4 recibidos" || resultado="FALLO (DNS o ping en la red hostil)"
        teclear "$sock" "dns noexiste.mone"
        esperar "$log" "No se encontro 'noexiste.mone': ese nombre no existe" || resultado="FALLO (DNS de un nombre que no existe)"
        # TCP: RST y datos falsos durante la descarga.
        teclear "$sock" "descargar http://prueba.mone/tcp"
        esperar "$log" "TCP resistente: OK" || resultado="FALLO (un ataque corto la conexion TCP)"
        if grep -aq "MALO" "$log"; then resultado="FALLO (datos TCP falsos entraron en la descarga)"; fi
        esperar "$hostil" "RED HOSTIL" || resultado="FALLO (la prueba de red hostil no termino)"
        if [ "$resultado" = "OK" ] && ! grep -q "RED HOSTIL: OK" "$hostil"; then
            resultado="FALLO ($(head -1 "$hostil"))"
        fi
        cat "$hostil" 2>/dev/null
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

    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        teclear "$sock" "esperar hola.exe"
        esperar "$log" "Hola desde un programa de Windows" || resultado="FALLO (no ejecuto el .exe de Windows)"
        esperar "$log" "(hola) termino con codigo 0" || resultado="FALLO (no ejecuto el .exe de Windows)"
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        teclear "$sock" "esperar vuelve.exe"
        esperar "$log" "(vuelve) termino con codigo 42" || resultado="FALLO (.exe sin DLL)"
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        teclear "$sock" "ejecutar flotante.exe"
        teclear "$sock" "esperar flotante.exe"
        esperar "$log" "(flotante) termino con codigo 0" || resultado="FALLO (registros SSE)"
        if grep -q "INCORRECTO" "$log"; then resultado="FALLO (registros SSE mezclados)"; fi
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        teclear "$sock" "esperar falta.exe"
        esperar "$log" "FuncionQueNoExiste de kernel32.dll" || resultado="FALLO (no aviso de una funcion que falta)"
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        teclear "$sock" "esperar holamundo.exe"
        esperar "$log" "Hola, mundo desde printf en MONE." || resultado="FALLO (printf de msvcrt de Wine)"
        esperar "$log" "(holamundo) termino con codigo 0" || resultado="FALLO (holamundo.exe no uso bien archivos)"
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        teclear "$sock" "esperar hilos.exe"
        esperar "$log" "Hilos: todo correcto" || resultado="FALLO (hilos de un programa de Windows)"
        esperar "$log" "(hilos) termino con codigo 0" || resultado="FALLO (no termino el programa con varios hilos)"
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        teclear "$sock" "esperar registro.exe"
        esperar "$log" "Registro: todo correcto" || resultado="FALLO (registro de Windows)"
        esperar "$log" "(registro) termino con codigo 0" || resultado="FALLO (registro.exe)"
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        teclear "$sock" "esperar padre.exe"
        esperar "$log" "Procesos: todo correcto" || resultado="FALLO (un programa no pudo abrir otros)"
        esperar "$log" "(padre) termino con codigo 0" || resultado="FALLO (padre.exe)"
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        # Etapa 7b: /sistema no se puede cambiar, y el programa y kernel32
        # quedan en otra dirección en cada ejecución (ASLR).
        teclear "$sock" "esperar seguro.exe"
        esperar "$log" "Protecciones: OK" || resultado="FALLO (un programa pudo cambiar /sistema)"
        esperar "$log" "(seguro) termino con codigo 0" || resultado="FALLO (seguro.exe)"
        teclear "$sock" "esperar seguro.exe"
        esperar_n "$log" "(seguro) termino con codigo 0" 2 || resultado="FALLO (seguro.exe, segunda vez)"
        bases=$(grep -a "Base del programa:" "$log" | tr -d '\r' | sort -u | wc -l)
        kbases=$(grep -a "Base de kernel32:" "$log" | tr -d '\r' | sort -u | wc -l)
        if [ "$resultado" = "OK" ] && { [ "$bases" -lt 2 ] || [ "$kbases" -lt 2 ]; }; then
            resultado="FALLO (las direcciones no cambian entre ejecuciones: sin ASLR)"
        fi
        teclear "$sock" "escribir /sistema/intruso.txt hola"
        esperar "$log" "protegido contra cambios" || resultado="FALLO (la consola pudo escribir en /sistema)"
        teclear "$sock" "seguridad"
        esperar "$log" "/sistema protegido contra cambios" || resultado="FALLO (comando seguridad)"
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        # Usuarios: arturo crea a "ana" (normal); ana no puede leer la lista
        # de usuarios, ni entrar en la carpeta de arturo, ni instalar en
        # /programas; sí puede usar su carpeta. Una contraseña equivocada no
        # entra. Al final vuelve arturo.
        teclear "$sock" "usuario-nuevo ana"
        teclear "$sock" "Gamba2026"
        teclear "$sock" "Gamba2026"
        esperar "$log" "Usuario ana creado" || resultado="FALLO (no creo un usuario)"
        teclear "$sock" "salir"
        esperar "$log" "Sesion de arturo cerrada" || resultado="FALLO (no cerro la sesion)"
        teclear "$sock" "ana"
        teclear "$sock" "equivocada"
        esperar "$log" "Usuario o contrasena incorrectos" || resultado="FALLO (entro con una contrasena equivocada)"
        teclear "$sock" "ana"
        teclear "$sock" "Gamba2026"
        esperar "$log" "Sesion iniciada: ana." || resultado="FALLO (ana no pudo entrar)"
        teclear "$sock" "leer /configuracion/usuarios.txt"
        teclear "$sock" "escribir /usuarios/arturo/espia.txt hola"
        teclear "$sock" "escribir /programas/virus.exe hola"
        esperar_n "$log" "no tienes permiso" 3 || resultado="FALLO (ana toco algo que no es suyo)"
        teclear "$sock" "escribir /usuarios/ana/mia.txt mi nota"
        teclear "$sock" "leer /usuarios/ana/mia.txt"
        esperar "$log" "mi nota" || resultado="FALLO (ana no pudo usar su carpeta)"
        teclear "$sock" "esperar cmd.exe /c type C:\\configuracion\\usuarios.txt"
        esperar "$log" "(cmd) termino con codigo" || resultado="FALLO (cmd.exe como ana)"
        if grep -aq ":admin:" "$log"; then resultado="FALLO (un programa leyo la lista de usuarios)"; fi
        teclear "$sock" "salir"
        teclear "$sock" "arturo"
        teclear "$sock" "Camaron26"
        esperar_n "$log" "Sesion iniciada: arturo (administrador)" 2 || resultado="FALLO (arturo no pudo volver)"
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        # Apps aisladas: cmd.exe aislado no lee un archivo de la raíz ni
        # escribe fuera de la carpeta del usuario, pero sí escribe en ella.
        teclear "$sock" "escribir /secreto.txt clave1234"
        teclear "$sock" "aislado cmd.exe /c type C:\\secreto.txt"
        esperar "$log" "aislado: solo ve /sistema" || resultado="FALLO (no abrio un programa aislado)"
        esperar "$log" "(cmd) termino con codigo" || resultado="FALLO (cmd.exe aislado)"
        teclear "$sock" "aislado cmd.exe /c echo hola aislado> C:\\usuarios\\arturo\\aislado.txt"
        teclear "$sock" "aislado cmd.exe /c echo malo> C:\\malo.txt"
        esperar_n "$log" "(cmd) termino con codigo" 3 || resultado="FALLO (cmd.exe aislado no termino)"
        teclear "$sock" "leer /usuarios/arturo/aislado.txt"
        esperar "$log" "hola aislado" || resultado="FALLO (la app aislada no pudo usar la carpeta del usuario)"
        teclear "$sock" "leer /malo.txt"
        esperar "$log" "No se pudo leer '/malo.txt'" || resultado="FALLO (la app aislada escribio fuera de su lugar)"
        if [ "$(grep -ac clave1234 "$log")" != "1" ]; then resultado="FALLO (la app aislada leyo un archivo ajeno)"; fi
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        teclear "$sock" "esperar cmd.exe /c ver"
        esperar "$log" "Microsoft Windows 10.0.19045" || resultado="FALLO (cmd.exe de Wine)"
        esperar "$log" "(cmd) termino con codigo 0" || resultado="FALLO (cmd.exe no termino bien)"
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        # 7-Zip real, lanzado por cmd (busca 7za en PATH): comprime una
        # carpeta, la extrae en otra y se compara el archivo extraído.
        teclear "$sock" 'esperar cmd.exe /c 7za a -bd C:\prueba.7z C:\documentos && 7za x -bd -y -oC:\sale C:\prueba.7z'
        esperar "$log" "Everything is Ok" || resultado="FALLO (7-Zip no comprimio)"
        esperar "$log" "Extracting archive: C:" || resultado="FALLO (7-Zip no extrajo)"
        esperar_n "$log" "(cmd) termino con codigo 0" 2 || resultado="FALLO (7-Zip termino con error)"
        teclear "$sock" "suma \"/sale/documentos/plan de MONE.md\""
        esperar "$log" "CRC32 $SUMA_PLAN" || resultado="FALLO (7-Zip extrajo un archivo distinto)"
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        teclear "$sock" "esperar archivos"
        esperar "$log" "(archivos) termino con codigo 0" || resultado="FALLO (un programa no pudo usar archivos)"
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        teclear "$sock" "carpeta /notas"
        teclear "$sock" "escribir /notas/dia.txt Hoy compré pan"
        teclear "$sock" "agregar /notas/dia.txt y café"
        teclear "$sock" "leer /notas/dia.txt"
        esperar "$log" "y café" || resultado="FALLO (no escribio un archivo)"
    fi
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        teclear "$sock" "copiar \"/documentos/plan de MONE.md\" /notas"
        teclear "$sock" "mover /notas /guardado"
        teclear "$sock" "suma \"/guardado/plan de MONE.md\""
        esperar "$log" "CRC32 $SUMA_PLAN" || resultado="FALLO (la copia no es identica)"
    fi
    if [ "$resultado" = "OK" ] && [ -n "${NTFS:-}" ]; then
        teclear "$sock" "leer \"/discos/disco1p1/Archivos de programa/Prueba/léeme.txt\""
        esperar "$log" "Hola desde NTFS. Ñandú" || resultado="FALLO (no leyo NTFS)"
    fi
    if [ "$resultado" = "OK" ] && [ -n "${NTFS:-}" ]; then
        teclear "$sock" "suma /discos/disco1p1/fragmentado.bin"
        esperar "$log" "CRC32 $SUMA_FRAGMENTADO" || resultado="FALLO (archivo NTFS fragmentado mal leido)"
    fi
    if [ "$resultado" = "OK" ] && [ -n "${NTFS:-}" ]; then
        teclear "$sock" "leer /discos/disco1p1/muchos/archivo-321.txt"
        esperar "$log" "Soy el archivo 321." || resultado="FALLO (no encontro en una carpeta NTFS grande)"
    fi

    if [ "$resultado" = "OK" ]; then
        # Escritorio: arrastrar "Acerca de MONE" con el mouse, volver a la
        # consola con un clic y regresar a la pantalla de texto.
        teclear "$sock" "escritorio"
        if esperar "$log" "\[escritorio\] abierto"; then
            tam=$(grep -a -o "\[escritorio\] abierto: [0-9]*x[0-9]*" "$log" | head -1 | sed 's/.*: //')
            ancho=${tam%x*}
            alto=${tam#*x}
            # El puntero empieza en el centro; la barra de "Acerca de MONE"
            # está en (ancho - 230, 84) y la consola en (100, 200).
            dx=$((ancho - 230 - ancho / 2)); dy=$((84 - alto / 2))
            monitor "$sock" "mouse_move $dx $dy" "mouse_button 1" "mouse_move -150 100" "mouse_move -150 100" "mouse_button 0"
            esperar "$log" "\[escritorio\] movida: Acerca de MONE" || resultado="FALLO (no se pudo arrastrar una ventana)"
            # Llevar el puntero a la esquina (0,0) para no depender de dónde
            # quedó, y de ahí a la consola.
            monitor "$sock" "mouse_move -2000 -2000" "mouse_move -2000 -2000" "mouse_move 100 200" "mouse_button 1" "mouse_button 0"
            esperar "$log" "\[escritorio\] al frente: Consola de MONE" || resultado="FALLO (un clic no trajo la consola al frente)"
            if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
                # Un programa de Windows con ventana: escribir en su casilla,
                # apretar "Saludar" (cambia el título) y luego "Cerrar".
                teclear "$sock" "esperar ventana.exe"
                if esperar "$log" "\[escritorio\] ventana nueva: Hola desde Windows"; then
                    cli=$(grep -a -o "ventana nueva: Hola desde Windows | cliente [0-9]*,[0-9]*" "$log" | head -1 | sed 's/.*cliente //')
                    cx=${cli%,*}
                    cy=${cli#*,}
                    sleep 1
                    teclear "$sock" "MONE"
                    monitor "$sock" "mouse_move -2000 -2000" "mouse_move -2000 -2000" "mouse_move $((cx + 280)) $((cy + 63))" "mouse_button 1" "mouse_button 0"
                    esperar "$log" "\[escritorio\] titulo: ¡Hola, MONE!" || resultado="FALLO (la ventana no recibio el teclado o el clic en Saludar)"
                    monitor "$sock" "mouse_move 70 166" "mouse_button 1" "mouse_button 0"
                    esperar "$log" "\[escritorio\] ventana cerrada: ¡Hola, MONE!" || resultado="FALLO (el boton Cerrar no cerro la ventana)"
                    esperar "$log" "(ventana) termino con codigo 7" || resultado="FALLO (ventana.exe no termino bien)"
                else
                    resultado="FALLO (ventana.exe no abrio su ventana)"
                fi
            fi
            if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
                # Menús, un cuadro de diálogo, imágenes BMP y cambiar el
                # tamaño: dibujos.exe. Su "cliente" incluye la barra de menú
                # (20 puntos); el marco empieza 1 punto a la izquierda y 28
                # arriba.
                teclear "$sock" "esperar dibujos.exe"
                if esperar "$log" "\[escritorio\] ventana nueva: Dibujos de MONE"; then
                    cli=$(grep -a -o "ventana nueva: Dibujos de MONE | cliente [0-9]*,[0-9]* [0-9]*x[0-9]*" "$log" | head -1 | sed 's/.*cliente //')
                    pos=${cli% *}; tam=${cli#* }
                    cx=${pos%,*}; cy=${pos#*,}; cw=${tam%x*}; ch=${tam#*x}
                    sleep 1
                    # Arrastrar la esquina de abajo a la derecha 100 x 60 puntos.
                    monitor "$sock" "mouse_move -2000 -2000" "mouse_move -2000 -2000" "mouse_move $((cx + cw - 6)) $((cy + ch - 6))" \
                        "mouse_button 1" "mouse_move 50 30" "mouse_move 50 30" "mouse_button 0"
                    esperar "$log" "\[escritorio\] tamano: Dibujos de MONE | $((cw + 100))x$((ch + 60))" || resultado="FALLO (no cambio el tamano de la ventana)"
                    esperar "$log" "\[escritorio\] titulo: Dibujos $((cw + 100))x$((ch + 40))" || resultado="FALLO (el programa no recibio WM_SIZE)"
                    # Archivo > Acerca de... abre el cuadro de diálogo; su OK lo cierra.
                    monitor "$sock" "mouse_move -2000 -2000" "mouse_move -2000 -2000" "mouse_move $((cx + 20)) $((cy + 10))" "mouse_button 1" "mouse_button 0"
                    sleep 1
                    monitor "$sock" "mouse_move 20 23" "mouse_button 1" "mouse_button 0"
                    if esperar "$log" "\[escritorio\] ventana nueva: Acerca de Dibujos"; then
                        dlg=$(grep -a -o "ventana nueva: Acerca de Dibujos | cliente [0-9]*,[0-9]*" "$log" | head -1 | sed 's/.*cliente //')
                        dx=${dlg%,*}; dy=${dlg#*,}
                        sleep 1
                        monitor "$sock" "mouse_move -2000 -2000" "mouse_move -2000 -2000" "mouse_move $((dx + 160)) $((dy + 130))" "mouse_button 1" "mouse_button 0"
                        esperar "$log" "\[escritorio\] titulo: Dialogo: OK" || resultado="FALLO (el OK del cuadro de dialogo no respondio)"
                    else
                        resultado="FALLO (el menu no abrio el cuadro de dialogo)"
                    fi
                    # Botón verde: agrandar (queda arriba a la izquierda, bajo la barra de 30
                    # puntos); botón rojo: cerrar.
                    monitor "$sock" "mouse_move -2000 -2000" "mouse_move -2000 -2000" "mouse_move $((cx + 57)) $((cy - 14))" "mouse_button 1" "mouse_button 0"
                    esperar "$log" "\[escritorio\] tamano: Dialogo: OK" || resultado="FALLO (el boton verde no agrando la ventana)"
                    monitor "$sock" "mouse_move -2000 -2000" "mouse_move -2000 -2000" "mouse_move 17 44" "mouse_button 1" "mouse_button 0"
                    esperar "$log" "(dibujos) termino con codigo 5" || resultado="FALLO (dibujos.exe no termino bien o sus imagenes BMP salieron mal)"
                else
                    resultado="FALLO (dibujos.exe no abrio su ventana)"
                fi
            fi
            if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
                # El Bloc de notas de Wine, en español: escribir, copiar y
                # pegar con Ctrl+A/C/Fin/V, guardar con Ctrl+S en el cuadro
                # "Guardar como" y cerrar con el botón rojo. El archivo se
                # revisa después con su CRC32.
                teclear "$sock" "esperar notepad.exe"
                if esperar "$log" "\[escritorio\] titulo: .* - Bloc de notas"; then
                    cli=$(grep -a -o "ventana nueva: Notepad | cliente [0-9]*,[0-9]*" "$log" | head -1 | sed 's/.*cliente //')
                    cx=${cli%,*}; cy=${cli#*,}
                    sleep 1
                    teclear "$sock" "Hola desde el Bloc de notas."
                    monitor "$sock" "sendkey ctrl-a" "sendkey ctrl-c" "sendkey ctrl-end" "sendkey ctrl-v" "sendkey ctrl-s"
                    if esperar "$log" "\[escritorio\] ventana nueva: Guardar como"; then
                        sleep 1
                        teclear "$sock" 'C:\documentos\nota'
                        esperar "$log" "\[escritorio\] titulo: nota.txt - Bloc de notas" || resultado="FALLO (el Bloc de notas no guardo el archivo)"
                    else
                        resultado="FALLO (Ctrl+S no abrio Guardar como)"
                    fi
                    monitor "$sock" "mouse_move -2000 -2000" "mouse_move -2000 -2000" "mouse_move $((cx + 17)) $((cy - 14))" "mouse_button 1" "mouse_button 0"
                    esperar "$log" "(notepad) termino con codigo 0" || resultado="FALLO (el Bloc de notas no se cerro bien)"
                else
                    resultado="FALLO (el Bloc de notas no abrio su ventana en español)"
                fi
            fi
            if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
                # El Administrador de archivos de 7-Zip abre ejemplo.7z,
                # selecciona todo (Ctrl+A), lo copia afuera (F5 y Enter en
                # el cuadro "Copiar") y se cierra con el botón rojo. El
                # plan extraído se revisa después con su CRC32.
                teclear "$sock" 'esperar /programas/7-Zip/7zFM.exe C:\documentos\ejemplo.7z'
                if esperar "$log" "\[escritorio\] titulo: C:.documentos.ejemplo.7z"; then
                    cli=$(grep -a -o "ventana nueva: 7-Zip | cliente [0-9]*,[0-9]*" "$log" | head -1 | sed 's/.*cliente //')
                    cx=${cli%,*}; cy=${cli#*,}
                    sleep 2
                    monitor "$sock" "sendkey ctrl-a" "sendkey f5"
                    if esperar "$log" "\[escritorio\] ventana nueva: Copy"; then
                        sleep 1
                        monitor "$sock" "sendkey ret"
                        esperar "$log" "\[escritorio\] ventana cerrada: 100% Copiando" || resultado="FALLO (7-Zip no extrajo con el cuadro Copiar)"
                    else
                        resultado="FALLO (F5 no abrio el cuadro Copiar de 7-Zip)"
                    fi
                    sleep 1
                    monitor "$sock" "mouse_move -2000 -2000" "mouse_move -2000 -2000" "mouse_move $((cx + 17)) $((cy - 14))" "mouse_button 1" "mouse_button 0"
                    esperar "$log" "(7zFM) termino con codigo 0" || resultado="FALLO (el Administrador de archivos de 7-Zip no se cerro bien)"
                else
                    resultado="FALLO (el Administrador de archivos de 7-Zip no abrio ejemplo.7z)"
                fi
            fi
            teclear "$sock" "texto"
            esperar "$log" "De vuelta en la pantalla de texto" || resultado="FALLO (no volvio a la pantalla de texto)"
        else
            resultado="FALLO (no abrio el escritorio)"
        fi
    fi

    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        teclear "$sock" "suma /documentos/nota.txt"
        esperar "$log" "CRC32 $SUMA_NOTA" || resultado="FALLO (lo que guardo el Bloc de notas no es lo esperado)"
        teclear "$sock" "suma /documentos/ejemplo/plan.md"
        esperar_n "$log" "CRC32 $SUMA_PLAN" 3 || resultado="FALLO (7-Zip extrajo mal el plan de ejemplo.7z)"
    fi

    kill "$pid" 2>/dev/null
    wait "$pid" 2>/dev/null
    if [ "$resultado" = "OK" ] && [ "$disco" != "-" ]; then
        # La partición FAT empieza en 1 MiB.
        dd if="$copia" of="$copia.part" bs=1M skip=1 2>/dev/null
        if ! fsck.fat -n "$copia.part" > "build/fsck-$nombre.log" 2>&1; then
            resultado="FALLO (fsck.fat encontro errores, ver build/fsck-$nombre.log)"
        fi
        rm -f "$copia.part"
    fi
    rm -f "$copia"
    echo "$resultado  $nombre"
    sed 's/^/      /' "$log" | tr -d '\033' | grep -v "^      \[" || true
    if [ "$resultado" != "OK" ]; then
        fallos=$((fallos + 1))
    fi
}

# Lo que guarda el Bloc de notas: la línea escrita, copiada y pegada.
SUMA_NOTA=$(python3 -c "import zlib;print('%08x' % zlib.crc32(b'Hola desde el Bloc de notas.\\r\\n' * 2))")
SUMA_PLAN=$(python3 -c "import zlib;print('%08x' % zlib.crc32(open('docs/plan.md','rb').read()))")
SUMA_GRANDE=$(python3 scripts/servidor-http.py --suma)
# Servidor web de prueba: QEMU lo abre por cada conexión a 10.0.2.100:80.
WEB="guestfwd=tcp:10.0.2.100:80-cmd:python3 $(pwd)/scripts/servidor-http.py"
# Servidores HTTPS de prueba en 10.0.2.101 (certificados de scripts/hacer-certificados.py):
# 443 bueno (ECDSA), 444 bueno (RSA, solo AES), 445 vencido, 446 de otro sitio,
# 447 de una autoridad desconocida, 448 firmado por quien no es autoridad, 449 solo TLS 1.2.
C="$(pwd)/build/certificados/prueba"
S="python3 $(pwd)/scripts/servidor-https.py"
for p in "443 bueno-ec" "444 bueno-rsa --aes" "445 vencido" "446 otro-sitio" "447 desconocido" "448 sin-permiso" "449 bueno-ec --tls12"; do
    set -- $p
    WEB="$WEB,guestfwd=tcp:10.0.2.101:$1-cmd:$S $C/$2.pem $C/$2.key ${3:-}"
done
set --
# Eco UDP en el anfitrión: MONE lo ve en 10.0.2.2:20780.
python3 scripts/eco-udp.py 20780 &
ECO_UDP=$!
trap 'kill "$ECO_UDP" 2>/dev/null' EXIT
SUMA_FRAGMENTADO=$(python3 scripts/make-ntfs-disk.py --sumas | cut -d" " -f1)

# Red: cada configuración prueba otra tarjeta (o ninguna).
NTFS=build/disco-ntfs.img probar bios-mbr-ntfs build/disco-mbr.img -m 512M -nic "user,model=e1000,$WEB"
# Procesador con las protecciones SMEP, SMAP y UMIP (etapa 7b); las demás
# configuraciones prueban un procesador sin ellas.
CPU_SEGURO="qemu64,+smep,+smap,+umip,+rdrand"
probar uefi-gpt build/disco-gpt.img -m 512M -bios "$OVMF" -cpu "$CPU_SEGURO" -nic "user,model=e1000e,$WEB"
probar uefi-nvme-gpt nvme:build/disco-gpt.img -m 512M -bios "$OVMF" -nic "user,model=rtl8139,$WEB"
probar bios-4cpu-4g-gpt build/disco-gpt.img -m 4G -smp 4 -cpu "$CPU_SEGURO" -nic "user,model=virtio-net-pci,$WEB"
RED_HOSTIL=1 probar bios-sin-disco - -m 512M -nic none

exit "$fallos"
