# Seguridad de MONE / MONE security

## Español

### Cómo avisar de un fallo de seguridad

Si encuentras una forma de atacar MONE (que un programa lea o cambie lo que no
es suyo, haga caer el sistema, se salte una protección, etc.), **no abras un
issue público**. Avísanos en privado desde la pestaña **Security** del
repositorio, con el botón **Report a vulnerability** ("Informar de una
vulnerabilidad").

Cuenta qué hiciste, qué pasó y, si puedes, un programa o pasos para repetirlo.
Respondemos en menos de 7 días. Cuando el arreglo esté publicado, el aviso se
hace público y, si quieres, aparece tu nombre como quien lo encontró.

### Qué protege MONE hoy

- SMEP, SMAP y UMIP del procesador (si los tiene).
- Memoria de datos no ejecutable (NX) en el kernel y en los programas.
- Direcciones al azar: programas, DLL, pilas y memoria (ASLR) y el kernel (KASLR).
- Pila del kernel protegida contra desbordamientos.
- El kernel revisa cada dirección y tamaño que le pasa un programa y copia los
  datos antes de usarlos.
- `/sistema` es de solo lectura mientras MONE funciona.
- Usuarios con contraseña (PBKDF2-SHA-256, 200 000 vueltas): cada uno solo
  entra en su carpeta, y solo los administradores instalan programas.
- Cada programa tiene su propia memoria, y solo puede tocar sus propias ventanas.
- Apps aisladas (`aislado <programa>`): solo ven su carpeta, `/sistema` y la
  carpeta del usuario.
- Las apps aisladas no tienen red; cada programa solo usa sus propios
  sockets.
- Cortafuegos por programa (`cortafuegos bloquear <programa>`, solo
  administradores): las reglas viven en `/configuracion`, que ningún programa
  puede tocar; los hijos de un programa bloqueado también quedan sin red, y
  bloquear corta enseguida sus conexiones abiertas.
- HTTPS: TLS 1.3 solamente (X25519, ChaCha20-Poly1305, AES-128-GCM),
  certificado siempre revisado (cadena hasta una autoridad de
  `/sistema/certificados`, fechas, nombre del sitio solo por subjectAltName,
  cA, uso de clave, largo de cadena, restricciones de nombres, extensiones
  críticas desconocidas = rechazo), sin SHA-1, RSA de al menos 2048 bits,
  cifrado sin tiempos que dependan de la clave, y secretos borrados al
  cerrar. `make prueba-cripto` lo prueba con AddressSanitizer y
  certificados alterados al azar. Los discos de prueba traen además
  `/sistema/certificados/pruebas.der` (autoridades de prueba): un MONE de
  verdad no debe traerlo.
- HTTPS para los programas de Windows (`winhttp.dll`, `wininet.dll`): el
  cifrado y la revisión del certificado los hace el kernel (`MNET_TLS`), no
  el programa, así que un programa no puede apagar la revisión: las opciones
  para "ignorar errores del certificado" se niegan. Redirecciones nunca de
  https a http; las respuestas del servidor se revisan (cabeceras de hasta
  16 KB, un solo Content-Length, trozos válidos) y una descarga cortada es un
  error, no un archivo a medias.
- Wifi: solo WPA2-Personal con CCMP (o redes abiertas); WEP, WPA1/TKIP,
  WPA3 y redes que exigen PMF se rechazan. El saludo de 4 pasos revisa MIC,
  contador y ANonce, y que el RSN del mensaje 3 sea el anunciado (contra
  rebajas); una clave puesta nunca se reinicia (KRACK); con claves puestas
  se tira todo lo que llegue sin cifrar o con PN repetido. Sin PMF, una
  trama de "desconexión" falsa todavía puede sacarnos de la red (como en
  casi todos los equipos con WPA2). `make prueba-red` lo ataca con un punto
  de acceso falso. Las redes guardadas no guardan la contraseña, solo la
  PMK de cada red, en /configuracion/wifi.txt (solo el kernel lo lee; el
  disco todavía no va cifrado, así que quien tenga el disco en la mano
  puede entrar a esas redes, pero no saber la contraseña).
- UDP para los programas: puerto al azar, sin difusión, sin puertos fijos
  (no hay servidores), cola de tamaño fijo por socket y, con `connect`, solo
  se acepta lo que manda esa dirección.
- Red: cada paquete que llega se mide y se revisa antes de usarlo; se
  descartan fragmentos IP, paquetes falsificados y ecos a la difusión; las
  respuestas de ping tienen un límite por segundo; la tabla ARP no acepta
  respuestas que nadie pidió; MONE no abre ningún puerto (no hay servidores
  escuchando). DNS con puerto y número al azar, y TCP que solo acepta un RST
  con el número exacto. Una prueba automática ataca a MONE con un enrutador
  falso (`scripts/red-hostil.py`): DHCP, ARP, DNS y TCP falsos.

Todavía no hay cifrado del disco: quien saca el disco y lo lee en otra PC ve
los archivos. Viene más adelante (ver el plan). MONE es un proyecto joven: no
lo uses todavía para datos importantes.

## English

### How to report a security bug

If you find a way to attack MONE (a program reading or changing what is not
its own, crashing the system, bypassing a protection, etc.), **do not open a
public issue**. Tell us privately from the repository's **Security** tab, with
the **Report a vulnerability** button.

Tell us what you did, what happened and, if you can, a program or steps to
reproduce it. We answer within 7 days. When the fix is published the report
becomes public and, if you want, you are credited as the finder.

### What MONE protects today

- The processor's SMEP, SMAP and UMIP (when present).
- Non-executable data memory (NX) in the kernel and in programs.
- Random addresses: programs, DLLs, stacks and memory (ASLR) and the kernel (KASLR).
- Kernel stack protected against overflows.
- The kernel checks every address and size a program passes to it and copies
  the data before using it.
- `/sistema` is read-only while MONE runs.
- Users with passwords (PBKDF2-SHA-256, 200,000 rounds): each one can only
  enter their own folder, and only administrators install programs.
- Each program has its own memory and can only touch its own windows.
- Isolated apps (`aislado <program>`): they only see their folder, `/sistema`
  and the user's folder.
- Isolated apps have no network; each program can only use its own
  sockets.
- Per-program firewall (`cortafuegos bloquear <program>`, administrators
  only): the rules live in `/configuracion`, which no program can touch;
  children of a blocked program also have no network, and blocking cuts its
  open connections right away.
- HTTPS: TLS 1.3 only (X25519, ChaCha20-Poly1305, AES-128-GCM), the
  certificate is always checked (chain up to an authority in
  `/sistema/certificados`, dates, site name only through subjectAltName, cA,
  key usage, path length, name constraints, unknown critical extensions =
  refused), no SHA-1, RSA of at least 2048 bits, encryption without
  key-dependent timing, and secrets wiped on close. `make prueba-cripto`
  tests it with AddressSanitizer and randomly altered certificates. Test
  disks also carry `/sistema/certificados/pruebas.der` (test authorities): a
  real MONE must not ship it.
- HTTPS for Windows programs (`winhttp.dll`, `wininet.dll`): encryption and
  the certificate check are done by the kernel (`MNET_TLS`), not by the
  program, so a program cannot turn the check off: options to "ignore
  certificate errors" are refused. Redirects never go from https to http;
  server responses are checked (headers up to 16 KB, a single
  Content-Length, valid chunks) and a cut-off download is an error, not a
  half file.
- Wi-Fi: only WPA2-Personal with CCMP (or open networks); WEP, WPA1/TKIP,
  WPA3 and networks that require PMF are refused. The 4-way handshake checks
  MIC, counter and ANonce, and that the RSN in message 3 is the announced one
  (against downgrades); an installed key is never reset (KRACK); with keys
  installed, anything unencrypted or with a repeated PN is dropped. Without
  PMF, a forged "disconnect" frame can still kick us off the network (as on
  almost all WPA2 devices). `make prueba-red` attacks it with a fake access
  point. Saved networks do not store the password, only each network's PMK,
  in /configuracion/wifi.txt (only the kernel reads it; the disk is not
  encrypted yet, so someone holding the disk can join those networks, but
  cannot learn the password).
- UDP for programs: random port, no broadcast, no fixed ports (no servers),
  a fixed-size queue per socket and, after `connect`, only what that address
  sends is accepted.
- Network: every incoming packet is measured and checked before it is used;
  IP fragments, forged packets and echoes to the broadcast address are
  dropped; ping replies are rate-limited; the ARP table does not accept
  replies nobody asked for; MONE opens no ports (no servers listening). DNS
  uses a random port and number, and TCP only accepts a RST with the exact
  number. An automatic test attacks MONE with a fake router
  (`scripts/red-hostil.py`): fake DHCP, ARP, DNS and TCP.

There is no disk encryption yet: anyone who takes the disk out and reads it on
another PC sees the files. It comes later (see the plan). MONE is a young
project: do not use it for important data yet.
