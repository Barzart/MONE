<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/logo/mone-coral-oscuro.svg">
    <img src="docs/logo/mone-coral-claro.svg" alt="MONE" width="360">
  </picture>
</p>

# MONE

*Español · [English](README.en.md)*

MONE es un sistema operativo libre y gratuito para la comunidad, escrito desde cero, cuyo objetivo es ejecutar programas de Windows en PCs viejas y nuevas.

MONE tiene dos idiomas principales, español e inglés, al mismo nivel: al instalarlo o al entrar por primera vez pregunta cuál usar. La documentación del proyecto se escribe en los dos idiomas.

El plan completo (arquitectura, etapas, herramientas, licencia y comparación con ReactOS y Wine) está en [docs/plan.md](docs/plan.md).

## Estado

- **Hito 1:** el kernel arranca con el cargador Limine tanto con BIOS como con UEFI.
- **Etapa 3 (kernel básico):**
  - Tablas del procesador (GDT, TSS, IDT) y excepciones con informe de error.
  - Memoria física, tablas de páginas propias y montículo del kernel (`kmalloc`).
  - ACPI, APIC local y de E/S, temporizador a 100 Hz y teclado PS/2 en distribución latinoamericana.
  - Hilos y planificador por turnos de 10 ms con expropiación.
  - Procesos en modo usuario, cada uno con su propio espacio de memoria, cargados desde ejecutables ELF.
  - Llamadas al sistema (`exit`, `write`, `sleep`, `getpid`, `yield`, `uptime`).
  - Si un programa falla, MONE lo detiene y sigue funcionando.
  - Consola de comandos: `ayuda`, `programas`, `ejecutar`, `esperar`, `ps`, `memoria`, `tiempo`, `eco`, `limpiar`.

- **Etapa 4 (discos y archivos), primera parte:**
  - Búsqueda de dispositivos en el bus PCI.
  - Controlador de discos SATA (AHCI) que lee y escribe sectores.
  - Particiones MBR y GPT.
  - Lectura de FAT12/16/32 con nombres largos y acentos.
  - Programas que se cargan desde el disco (`/programas/*.elf`).
  - Comandos nuevos: `discos`, `pci`, `dir [ruta]`, `leer <archivo>`.

- **Etapa 4 (discos y archivos), segunda parte (etapa completa):**
  - Escritura en FAT12/16/32: crear, escribir, borrar, mover y cambiar de nombre archivos y carpetas, con nombres largos.
  - Controlador de discos NVMe.
  - Lectura de NTFS (el sistema de archivos de Windows), incluidos archivos muy fragmentados y carpetas grandes. Los demás discos aparecen en `/discos/<nombre>`.
  - Llamadas al sistema para que los programas abran, lean, escriban y borren archivos.
  - Reloj de la PC (fecha y hora de los archivos).
  - Comandos nuevos: `escribir`, `agregar`, `copiar`, `mover`, `borrar`, `carpeta`, `espacio`, `suma`, `fecha`.

- **Hito 2: primer .exe de Windows.**
  - Cargador de programas de Windows (formato PE de 64 bits, `.exe` y `.dll`): secciones, reubicaciones, importaciones por nombre y por número, y funciones reenviadas entre DLL.
  - `ntdll.dll` y `kernel32.dll` propias de MONE (mínimas), en `/sistema/` del disco. En la etapa 6 se cambiaron por las de Wine.
  - Bloque del hilo (TEB) y del proceso (PEB) en `gs`, como esperan los programas de Windows.
  - Registros SSE guardados en cada cambio de programa.
  - `hola.exe`, compilado con MinGW igual que un programa para Windows, escribe en la consola de MONE: `esperar hola.exe`.
  - Si un programa usa una función que MONE todavía no tiene, lo dice con su nombre en lugar de fallar.

- **Etapa 6, parte 1: programas de Windows con las DLL de Wine.**
  - MONE usa las DLL de Windows del proyecto Wine 11.0 (`ntdll`, `kernelbase`, `kernel32`, `msvcrt`, `ucrtbase` y, desde la parte 2, `advapi32` y `sechost`) sin cambiarlas. En Linux, el `ntdll` de Wine habla con una parte de Wine para Linux; en MONE, esa parte la hace el propio kernel, que atiende las llamadas al sistema de Windows (más de 100 por ahora).
  - El kernel crea los procesos de Windows como lo hace Wine: proceso, hilo, pila, parámetros, entorno, memoria compartida con la hora (`KUSER_SHARED_DATA`) y el mapa de DLL de la API (`apisetschema`).
  - Memoria virtual de Windows (reservar, confirmar, proteger, consultar), secciones y archivos mapeados, archivos y carpetas del disco con rutas `C:\`, consola de Windows, eventos, mutex, semáforos y esperas.
  - Los errores de los programas (por ejemplo, un acceso a memoria inválido) llegan al programa como excepciones de Windows, para que los atrape con `try`/`except`.
  - Idioma español de México (es-MX) con las tablas de idioma de Wine.
  - `holamundo.exe`, un programa normal de C compilado con MinGW: usa `printf`, argumentos, memoria dinámica, crea, lee y borra un archivo, y pide la hora: `esperar holamundo.exe`.
  - Mensajes claros cuando falta algo, por ejemplo: `MONE: el programa uso FuncionQueNoExiste de kernel32.dll, que MONE todavia no tiene.`
  - Comando nuevo: `rastreo` muestra cada llamada al sistema de Windows y su resultado (para diagnosticar programas que no funcionan).

- **Etapa 6, parte 2: hilos y registro.**
  - Los programas de Windows pueden tener varios hilos: `CreateThread`, hilos suspendidos (`ResumeThread`), terminar un hilo o el programa entero con sus hilos, secciones críticas, eventos y esperas que despiertan al momento.
  - Registro de Windows en memoria (`RegCreateKey`, `RegSetValue`, `RegQueryValue`, enumerar y borrar), compartido por todos los programas mientras la PC está encendida. Se agregaron `advapi32` y `sechost` de Wine.
  - Programas de prueba: `hilos.exe` (4 hilos que suman a la vez, TLS, hilo suspendido) y `registro.exe`.
  - El comando `ps` muestra los hilos suspendidos.

- **Etapa 6, parte 3: un programa abre otros programas.**
  - `CreateProcess` funciona: el hijo recibe su línea de comandos, su carpeta, las variables de entorno del padre y, si se pide, su entrada y salida (por ejemplo, un archivo).
  - El padre espera al hijo y lee su código de salida, puede crearlo detenido y arrancarlo después, y puede terminarlo (`TerminateProcess`).
  - Programas de prueba: `padre.exe` y `hijo.exe`.
  - Como protección, hay un máximo de 64 programas abiertos a la vez.

- **Etapa 6, parte 4: programas de consola reales.**
  - La consola `cmd.exe` de Wine funciona en MONE, sola o con argumentos: `esperar cmd.exe` abre la consola de comandos de Windows (`dir`, `cd`, `echo`, `set`, `type`, `ver`, redirección a archivos, `&&`) y `esperar cmd.exe /c dir C:\programas` ejecuta un solo comando.
  - 7-Zip 26.00 de 64 bits (`7za.exe`, el programa oficial, sin cambios) comprime, prueba y extrae archivos `.7z`, también lanzado desde `cmd` porque `cmd` lo encuentra en `PATH`.
  - Versiones mínimas propias de `user32.dll`, `shell32.dll` y `oleaut32.dll` (en `user/sistema/`), con solo lo que usan estos programas de consola. Cuando MONE tenga ventanas se cambiarán por las completas de Wine. También se agregó `cryptbase.dll` de Wine.
  - Generador de números aleatorios del kernel (ChaCha20), alimentado por el procesador (RDRAND/RDSEED) y por el momento de las interrupciones. Lo usan los programas que piden números aleatorios seguros y el secreto con el que Windows protege punteros (`ProcessCookie`).
  - Los comandos `ejecutar` y `esperar` pasan argumentos a los programas de Windows y buscan los `.exe` también en `/sistema/`.
  - Correcciones: los largos de 32 bits de la consola llegaban con basura (salía memoria de más en pantalla), los comodines de Windows en nombres de archivo (`7za.*`), cambiar el tamaño de un archivo y lectura de líneas con autocompletado.

- **Etapa 7, parte 1: escritorio, ventanas y mouse.**
  - Controlador del mouse PS/2 con rueda (los mouse USB también funcionan cuando la PC los presenta como PS/2). Ningún clic se pierde aunque la pantalla tarde en dibujarse.
  - Dibujo propio en memoria: colores, transparencias, degradados, esquinas redondas, sombras y letras con acentos.
  - El comando `escritorio` abre el escritorio con el estilo del diseño aprobado: barra arriba pegada al borde (logo, escritorio actual, idioma ES/EN y reloj) y muelle abajo con el botón M y un ícono por ventana. `texto` vuelve a la pantalla de texto.
  - Ventanas que se arrastran con el mouse, se traen al frente con un clic y se esconden con los botones rojo y amarillo. El muelle las vuelve a mostrar.
  - La consola de MONE vive en una ventana: ahí funcionan los comandos, `cmd.exe` y 7-Zip. El teclado solo le escribe cuando está al frente.
  - Ventanas "Acerca de MONE" (pantalla, memoria, procesadores) y "Bienvenida".
  - La prueba automática abre el escritorio, arrastra una ventana con el mouse, trae la consola al frente con un clic y vuelve al texto.
  - Por ahora el reloj muestra la hora de la PC (UTC).

- **Etapa 7, parte 2: programas de Windows con ventanas.**
  - Los programas de Windows ya abren sus propias ventanas en el escritorio de MONE. `ventana.exe` (compilado con MinGW igual que para Windows) muestra texto, figuras, una casilla para escribir y dos botones.
  - `user32.dll` propia de MONE con ventanas: clases, mensajes (`GetMessage`, `DispatchMessage`, `PostQuitMessage`), pintar (`BeginPaint`, `InvalidateRect`), temporizadores, mouse y teclado, y los controles Botón, Casilla de verificación, Texto y Casilla de texto. `MessageBox` ahora abre un cuadro de verdad con sus botones.
  - `gdi32.dll` propia de MONE: pinceles, plumas, texto con acentos, rectángulos, elipses, líneas y puntos.
  - El kernel guarda la imagen de cada ventana, le manda al programa el mouse y el teclado de su ventana y cierra sus ventanas cuando el programa termina. El primer programa con ventana abre el escritorio solo.
  - Seguridad: un programa solo puede tocar sus propias ventanas (máximo 8), no puede quitarle el frente ni el teclado a otra ventana, y el kernel revisa cada tamaño y dirección que le pasa.
  - La prueba automática abre `ventana.exe`, escribe un nombre, aprieta "Saludar" (cambia el título) y "Cerrar".

- **Etapa 7, parte 3: tamaño, menús, cuadros de diálogo e imágenes.**
  - Las ventanas cambian de tamaño arrastrando la esquina de abajo a la derecha, y el botón verde las agranda a todo el escritorio (otro clic las devuelve). El programa recibe `WM_SIZE` y vuelve a pintar.
  - Menús: la barra de menú de la ventana, listas con submenús, marcas (✓ y opción única), opciones apagadas, `TrackPopupMenu` para menús emergentes, y menús desde los recursos del programa (`LoadMenu`).
  - Cuadros de diálogo desde los recursos (`DialogBoxParam`, `CreateDialogParam`, `EndDialog`), con Tab, Intro y Esc, y los controles Lista, Lista desplegable, Botón de opción y Marco de grupo.
  - Imágenes BMP (1, 4, 8, 24 y 32 bits) desde los recursos o un archivo (`LoadBitmap`, `LoadImage`), y en `gdi32.dll` dibujos en memoria (`CreateCompatibleDC`, `CreateDIBSection`), `BitBlt`, `StretchBlt` y `StretchDIBits`.
  - `dibujos.exe` es el programa de prueba: tiene menú, un cuadro de diálogo e imágenes como recursos (`.rc`), igual que un programa de Windows de siempre.
  - Seguridad: el kernel limita el tamaño y la posición que pide un programa, las ventanas sin marco (menús, listas) no pueden tapar la barra de arriba, y las imágenes y plantillas de diálogo se leen revisando cada tamaño.
  - La prueba automática cambia el tamaño de `dibujos.exe`, abre su menú, abre el cuadro de diálogo y aprieta OK, la agranda con el botón verde y la cierra con el rojo. El programa también revisa los colores de sus imágenes.

- **MONE Letra, la letra del sistema.**
  - MONE tiene su propia letra, "MONE Letra": una mezcla de Liberation Sans (parecida a Arial) y Liberation Serif (parecida a Times New Roman), en normal y negrita. Está en `fonts/`, con licencia SIL Open Font License 1.1.
  - Al compilar, `scripts/hacer-letra.py` la convierte en letras ya dibujadas con bordes suaves, en varios tamaños.
  - El escritorio la usa en la barra de arriba, los títulos de las ventanas, el reloj, el muelle y "Acerca de".
  - Los programas de Windows también la usan: `gdi32.dll` dibuja con ella y mide el texto (`GetTextExtentPoint32`, `GetTextMetrics`, `DrawText`), y `CreateFont` elige el tamaño y la negrita. Las letras de ancho fijo (Courier, Consolas) y la consola siguen con la letra de 8x16.

- **El Bloc de notas funciona en MONE.**
  - El Bloc de notas de Wine (`notepad.exe`) abre en español: se escribe, se copia y pega, se busca y reemplaza, se cambia la letra, y se abren y guardan archivos.
  - Teclado completo para los programas: flechas, Inicio, Fin, Supr, Re Pág, Av Pág, y atajos con Ctrl y Opción (Alt), como Ctrl+S o Ctrl+C (`TranslateAccelerator`, `GetKeyState`).
  - Portapapeles del sistema, compartido entre programas (`OpenClipboard`, `SetClipboardData`, `GetClipboardData`), de hasta 4 MiB.
  - Casilla de texto completa (`Edit`): varias líneas, ajuste de línea, selección con el mouse y el teclado, barras de desplazamiento, deshacer y los mensajes `EM_*`.
  - Nuevas DLL propias: `comdlg32.dll` con los cuadros de Abrir, Guardar como, Buscar, Reemplazar y Letra (imprimir todavía no: MONE avisa que aún no hay impresoras), `comctl32.dll` con la barra de estado, y `shlwapi.dll` con funciones de texto y rutas.
  - Wine se compila ahora con sus traducciones (`gettext`), así que sus programas salen en español.
  - Un arreglo pequeño al Bloc de notas de Wine (`scripts/wine-parches/`): "Reemplazar todo" no terminaba cuando ya no encontraba el texto.
  - La prueba automática abre el Bloc de notas, escribe, copia y pega, guarda con Ctrl+S en "Guardar como", lo cierra con el botón rojo y revisa el archivo guardado.

- **El Administrador de archivos de 7-Zip funciona en MONE.**
  - Es el primer programa de ventanas real de otra empresa: `7zFM.exe` de 7-Zip 26.00 (bajado de 7-zip.org con su SHA-256 fija, en `/programas/7-Zip/`), en español con su archivo de idioma.
  - Muestra la unidad C:, entra en carpetas, abre archivos `.7z` y los extrae con su cuadro "Copiar". El disco trae `/documentos/ejemplo.7z` para probarlo.
  - Nuevas piezas en `comctl32.dll`: la lista con columnas (`SysListView32`, con encabezado, orden, selección y teclado), la barra de herramientas, la barra "rebar", la casilla con iconos (`ComboBoxEx32`) y las listas de imágenes (`ImageList_*`).
  - `shell32.dll` da iconos de archivos, carpetas y unidades (`SHGetFileInfo`) y las carpetas especiales; nueva `ole32.dll` mínima.
  - `user32.dll`: menús extendidos (`MENUEX`), doble clic, menú con clic derecho, `SystemParametersInfo`, `WindowFromPoint`, casillas desplegables donde se puede escribir y texto que se corta con "..." si no cabe.
  - El kernel dice qué unidades hay (`NtQueryDirectoryObject`), para que `GetLogicalDrives` encuentre C:.
  - La prueba automática abre `ejemplo.7z` con el administrador, extrae todo con F5, lo cierra con el botón rojo y revisa el archivo extraído.

- **Etapa 7b, parte 1: protección de la memoria.** Para que sea difícil atacar MONE aunque un programa o el kernel tengan un error.
  - El procesador vigila al kernel: con **SMEP** el kernel nunca ejecuta código de un programa, con **SMAP** no puede leer ni escribir la memoria de un programa salvo en las copias revisadas, y con **UMIP** los programas no pueden ver dónde están las tablas del kernel. Se activan solas si el procesador las tiene (casi todas las PC desde 2014).
  - **Direcciones al azar (ASLR):** cada `.exe` y `.dll` que lo admite va a una dirección distinta en cada ejecución, igual que la pila y la memoria de los programas. El kernel también va a una dirección al azar en cada arranque (**KASLR**). Así un atacante no sabe dónde está lo que quiere atacar.
  - **Pila protegida:** el kernel se compila con un valor secreto en la pila de cada función; si un desbordamiento lo pisa, MONE se detiene antes de que el atacante tome el control.
  - El kernel ya no usa nunca directamente un puntero de un programa: los datos pasan por un búfer del kernel (antes, un programa con dos hilos podía hacer caer el sistema).
  - **`/sistema` protegido:** ningún programa ni la consola puede crear, cambiar, borrar ni renombrar nada en `/sistema` (las DLL, `cmd.exe`, la letra), ni llegar con trucos como `/programas/../sistema`. Leer sí se puede.
  - Comando nuevo `seguridad`: muestra qué protecciones están activas.
  - La prueba automática corre `seguro.exe` dos veces: comprueba que no puede tocar `/sistema` y que el programa y `kernel32.dll` quedan en direcciones distintas cada vez. Dos de las configuraciones de prueba usan un procesador con SMEP, SMAP y UMIP.
  - `SECURITY.md` explica cómo avisar de un fallo de seguridad en privado.

- **Etapa 7b, parte 2: usuarios con contraseña.**
  - La primera vez que MONE arranca con disco pide crear tu usuario, que será el administrador. Después, cada arranque pide usuario y contraseña. Sin disco se entra como invitado (no hay nada que guardar).
  - Las contraseñas nunca se guardan: se guarda una huella hecha con PBKDF2-SHA-256 (200 000 vueltas y una sal al azar), en `/configuracion/usuarios.txt`. Ningún programa ni usuario puede leer ese archivo, solo el kernel.
  - Tras cada contraseña equivocada hay que esperar más (1, 2, 4... hasta 30 segundos), y el tiempo de respuesta no revela si el usuario existe.
  - Cada usuario tiene su carpeta `/usuarios/<nombre>`: los demás usuarios no pueden entrar. Solo los administradores instalan en `/programas` y crean o borran usuarios.
  - Los programas que abres son tuyos: tienen tus mismos permisos, y los de Windows ven tu nombre en `USERNAME` y tu carpeta en `USERPROFILE`.
  - Comandos nuevos: `quien`, `usuarios`, `usuario-nuevo <nombre> [admin]`, `borrar-usuario <nombre>`, `contrasena` y `salir`.
  - La prueba automática crea el administrador, crea a "ana", prueba una contraseña equivocada, entra como ana y comprueba que no puede leer la lista de usuarios (ni con `cmd.exe`), ni entrar en la carpeta de otro, ni instalar programas.

- **Etapa 7b, parte 3: apps aisladas.**
  - `aislado <programa>` abre un programa en una "caja": solo puede leer `/sistema` y su propia carpeta (por ejemplo `/programas/7-Zip`), y solo puede escribir en tu carpeta personal y en `/temp`. No ve tus otros archivos, ni los de otros usuarios, ni el resto del disco.
  - Los programas que abra un programa aislado también quedan aislados.
  - En el registro de Windows, una app aislada solo cambia la parte del usuario (`HKEY_CURRENT_USER`), no la de la máquina que comparten todos los programas.
  - Los programas ya estaban separados entre sí: cada uno tiene su memoria y solo puede abrir sus propios procesos hijos.
  - `ps` muestra de qué usuario es cada programa y si está aislado.
  - La prueba automática abre `cmd.exe` aislado y comprueba que no puede leer un archivo de la raíz ni escribir allí, pero sí en la carpeta del usuario.

- **Etapa 7b, parte 4: pendientes de seguridad y estabilidad.**
  - El portapapeles: una app aislada solo lo lee cuando su ventana está al frente (cuando tú pegas en ella), así no puede espiar lo que copias en otros programas.
  - Una ventana sin marco grande (más de un cuarto de la pantalla) aparece en el muelle y se puede esconder: un programa ya no puede tapar el escritorio con una ventana que no se quita.
  - Las esperas de los programas de Windows ya no miran cada 10 ms: el hilo duerme hasta que algo cambia (un evento, un mutex, un hijo que termina) o se cumple el plazo. Gasta menos procesador y responde enseguida.
  - Un mutex cuyo hilo dueño termina queda libre y "abandonado", como en Windows. Antes guardaba un puntero a un hilo ya borrado.
  - La memoria del kernel (páginas y montículo) tiene candado: un cambio de hilo justo a la mitad ya no puede entregar la misma memoria dos veces. También deja todo listo para usar varios procesadores.
  - Sigue pendiente para más adelante: que varios hilos de un mismo programa de Windows hagan llamadas al kernel a la vez (hoy van de a una por programa, que es más seguro pero más lento).

- **Red, parte 1: cable, dirección IP y ping.** MONE se conecta a la red por cable.
  - Controlador para las tarjetas Intel PRO/1000 (**e1000**: la 82540EM que traen QEMU, VirtualBox y VMware, y otras de PC de escritorio) y **e1000e** (82574L y 82583V).
  - Pila de red propia: Ethernet, ARP, IPv4, ICMP (ping) y UDP.
  - **DHCP**: al conectar el cable, MONE pide una dirección al enrutador de casa y aprende la puerta de enlace y los servidores DNS. A mitad del préstamo lo renueva solo.
  - Comandos nuevos: `red` (tarjetas, dirección IP, DNS y paquetes) y `ping <ip>`.
  - Seguridad: todo lo que llega de la red se trata como hostil. Se miden las cabeceras antes de leerlas, se comprueban las sumas de control, se descartan los fragmentos IP, los paquetes que fingen venir de MONE y los ecos a la difusión, se limitan las respuestas de ping (50 por segundo) y la tabla ARP no deja que una respuesta falsa cambie la dirección del enrutador (contra el "envenenamiento de ARP").
  - La prueba automática usa la e1000 y la e1000e: obtiene la dirección por DHCP y hace ping a la puerta de enlace. Otra prueba conecta MONE a un enrutador falso (`scripts/red-hostil.py`) que le manda ofertas DHCP falsas, paquetes rotos, una inundación de pings y respuestas ARP falsas: MONE debe aguantar todo y seguir funcionando.

- **Red, parte 2: nombres (DNS), conexiones (TCP) y descargas.**
  - **DNS**: MONE convierte nombres como `ejemplo.com` en direcciones, preguntando a los servidores que dio el DHCP, y guarda las respuestas un rato (máximo 1 hora).
  - **TCP**: MONE abre conexiones a otras computadoras, con reenvío de lo que se pierde y control de la ventana (64 KiB). Solo conexiones de salida: MONE sigue sin escuchar en ningún puerto.
  - Comandos nuevos: `dns <nombre>`, `descargar http://... [archivo]` (sin archivo muestra el texto) y `conexiones`. `ping` también acepta nombres. HTTPS (cifrado) llega más adelante con TLS.
  - Seguridad DNS: cada pregunta sale de un puerto al azar con un número al azar; solo se cree una respuesta del servidor preguntado, con ese número, la misma pregunta y direcciones del nombre preguntado. Los nombres se leen con límites (contra bucles y paquetes cortados).
  - Seguridad TCP: número inicial y puerto al azar; un RST solo corta la conexión si trae el número exacto (RFC 5961), un SYN no la reinicia y los datos fuera de orden se descartan. La dirección de `descargar` se revisa para que nadie meta cabeceras falsas.
  - La prueba automática descarga de un servidor web de prueba (`scripts/servidor-http.py`) un texto, una redirección y 1 MiB que se revisa con su CRC32. El enrutador falso ahora también manda respuestas DNS falsas y ataca la conexión TCP con RST, SYN y datos falsos durante una descarga.

- **Red, parte 3: Winsock, internet para los programas de Windows.**
  - `ws2_32.dll` propia de MONE: `WSAStartup`, `socket`, `connect`, `send`, `recv`, `select`, `shutdown`, `closesocket`, `getaddrinfo`, `gethostbyname`, `inet_ntop` y las demás funciones básicas. El kernel hace el trabajo con su pila de red (llamadas `MNET_*`, ver `kernel/src/monenet.h`).
  - Por ahora TCP de salida e IPv4: los programas pueden conectarse a servidores, pero todavía no recibir conexiones de fuera (`listen` y `accept` dicen que no) ni usar UDP.
  - Seguridad: cada programa tiene sus propios sockets (no puede usar los de otro), los datos pasan siempre por un búfer del kernel, las conexiones se cierran solas cuando el programa termina, y **las apps aisladas no tienen red**.
  - Programa de prueba `internet.exe`: descarga una página con Winsock como lo haría cualquier programa de Windows. La prueba automática lo corre normal (descarga) y aislado (Windows le dice "sin permiso", error 10013).
  - Siguiente: más tarjetas (virtio-net, Realtek), UDP, cortafuegos, TLS para `https://` y wifi.

- **Red, parte 4: más tarjetas de red.**
  - **virtio-net** (especificación 1.x): la tarjeta de QEMU/KVM, Proxmox y muchas nubes. MONE lee sus estructuras de configuración desde las capacidades PCI y usa dos colas (recibir y mandar).
  - **Realtek RTL8139** (y las D-Link y Accton con el mismo chip): muy común en PC de los años 2000, buena para el "modo PC vieja". Su memoria se pide por debajo de 4 GiB, porque la tarjeta no entiende direcciones más altas.
  - Lo que manda cada tarjeta se mide antes de copiarlo; si el anillo de la RTL8139 parece roto, se reinicia.
  - La prueba automática ahora usa una tarjeta distinta en cada configuración: e1000, e1000e, virtio-net y RTL8139, todas con DHCP, ping, descargas y Winsock.
  - Siguiente: la Realtek moderna (RTL8111/8168, la más común en PC actuales), cortafuegos, UDP para los programas, TLS para `https://` y wifi.
- **Red, parte 5: UDP para los programas y cortafuegos.**
  - **UDP en Winsock**: los programas de Windows ya pueden usar `sendto`, `recvfrom`, `connect`, `send`, `recv` y `select` con sockets UDP (juegos en red, llamadas, DNS propio...). Cada socket recibe en un puerto al azar; todavía no se puede pedir un puerto fijo, así que siguen sin poder hacer de servidor.
  - Un socket UDP solo recibe lo que va dirigido a MONE (no difusiones) y, si el programa usó `connect`, solo lo que manda esa dirección y puerto. Si el programa no lee, lo que llega de más se tira (hasta 16 datagramas esperando).
  - **Cortafuegos por programa**: `cortafuegos` muestra los programas sin red; `cortafuegos bloquear <programa>` y `cortafuegos permitir <programa>` (solo administradores) quitan o devuelven la red. Bloquear corta enseguida las conexiones que ya tenía abiertas.
  - Los programas que abra un programa bloqueado también quedan sin red, para que no pueda saltarse la regla abriendo una copia suya con otro nombre.
  - Las reglas se guardan en `/configuracion/cortafuegos.txt`, que solo el sistema puede leer o cambiar: ningún programa puede desbloquearse solo.
  - Programa de prueba `udp.exe`: habla por UDP con un eco (`scripts/eco-udp.py`) y comprueba que un datagrama de otro puerto no entra en un socket conectado. La prueba automática también bloquea `internet.exe` con el cortafuegos (Windows le dice "sin permiso") y lo vuelve a permitir.
  - Siguiente: TLS para `https://`, la Realtek moderna (RTL8111/8168) y wifi.
- **Red, parte 6: HTTPS (conexiones seguras).**
  - `descargar https://...` funciona: MONE habla **TLS 1.3**, el cifrado de las páginas seguras, escrito desde cero en el kernel: acuerdo de claves X25519, cifrado ChaCha20-Poly1305 o AES-128-GCM, y firmas RSA (2048 a 4096 bits) y ECDSA (P-256 y P-384).
  - **El certificado del servidor siempre se revisa**: que lo haya firmado una autoridad de confianza, que esté vigente, que sea del sitio que pediste, y que cada autoridad intermedia de verdad tenga permiso de firmar. Si algo no cuadra, no se descarga nada y MONE explica por qué en español ("el certificado es de otro sitio", "está vencido"...).
  - Las autoridades de confianza son la lista de Mozilla (la misma que usan Firefox y Linux), en `/sistema/certificados`, que nadie puede cambiar mientras MONE funciona.
  - Solo TLS 1.3: los servidores que solo hablan TLS 1.2 o anterior se rechazan con un aviso claro (hoy son pocos). Tampoco hay reanudación de sesión ni 0-RTT: menos código, menos ataques.
  - El cifrado se hace sin tablas ni ramas que dependan de la clave (para que no se pueda adivinar midiendo tiempos). Por eso AES es lento sin ayuda del procesador, y MONE prefiere ChaCha20.
  - Pruebas: `make prueba-cripto` compila el mismo código del kernel en Linux con AddressSanitizer y lo compara con la biblioteca `cryptography` de Python (vectores, unas 150 firmas, cadenas de certificados buenas y malas, 9000 certificados alterados al azar y conexiones TLS reales). La prueba de arranque descarga por HTTPS (también 1 MiB) y comprueba que se rechazan certificados vencidos, de otro sitio, de una autoridad desconocida, firmados por quien no es autoridad y servidores TLS 1.2.
- **Red, parte 7: HTTPS para los programas de Windows.**
  - `winhttp.dll` y `wininet.dll` propias de MONE: las que usan los programas de Windows para bajar páginas (instaladores, actualizaciones, juegos...). WinHTTP: `WinHttpOpen`, `WinHttpConnect`, `WinHttpOpenRequest`, `WinHttpSendRequest`, `WinHttpReceiveResponse`, `WinHttpQueryHeaders`, `WinHttpReadData`, `WinHttpCrackUrl` y más. WinINet: `InternetOpenUrl`, `InternetReadFile`, `HttpOpenRequest`, `HttpSendRequest`, `HttpQueryInfo` y más (en A y W).
  - HTTPS lo hace el kernel: un programa pide "hazlo seguro" (`MNET_TLS`, en `ws2_32.dll` como `MoneSocketTls`) y el kernel cifra con su TLS 1.3 y revisa el certificado. El programa no puede saltarse la revisión.
  - Redirecciones (nunca de https a http), respuestas en trozos (chunked) y descargas cortadas (dan error en vez de un archivo a medias).
  - Programa de prueba `web.exe`: baja por HTTPS con WinHTTP y WinINet (también 1 MiB), sigue una redirección y comprueba que cada certificado malo da su error de Windows (12037 vencido, 12038 otro sitio, 12045 autoridad desconocida, 12175 los demás).
  - Por ahora: solo modo síncrono (sin `WINHTTP_FLAG_ASYNC`), sin proxy, sin caché ni cookies guardadas, sin FTP.
- **Red, parte 8: Realtek RTL8111/8168, la tarjeta con cable más común.**
  - Controlador para Realtek RTL8111/8168 (gigabit, la de casi todas las placas base de los últimos 15 años), RTL8169 (gigabit, PCI) y RTL8101/8102 (100 Mbit), y las D-Link, Linksys y US Robotics con esos chips. Las RTL8125 (2,5 gigabit) son otra cosa y todavía no.
  - Lo que manda la tarjeta se revisa: largo de cada trama, que venga entera y sin errores. Las tramas cortas se rellenan con ceros al mandarlas.
  - QEMU no emula esta tarjeta, así que `make prueba-red` (también en CI) prueba el controlador en Linux contra una tarjeta falsa, con AddressSanitizer: 300 tramas dando vueltas al anillo, anillo lleno, descriptores malos y 200 000 descriptores al azar. Falta probarla en una PC de verdad: al arrancar, MONE escribe la versión del chip (`version del chip ...`), que sirve para avisar si alguna no funciona.
  - Siguiente: wifi.
- **Wifi, parte 1: la parte común (sin tarjeta todavía).**
  - `kernel/src/wifi.c`: buscar redes, unirse (autenticación abierta y asociación) y el saludo de 4 pasos de **WPA2-Personal**; cada trama va cifrada con CCMP (AES). Para el resto de MONE una tarjeta wifi será una interfaz de red más, con DHCP y todo.
  - `kernel/src/wpa.c`: el cifrado de WPA2 (SHA-1, la clave a partir de la contraseña con PBKDF2, las claves de la conexión, AES Key Wrap y AES-CCM).
  - Seguridad: se revisa el MIC de cada mensaje del saludo, que su contador siempre suba y que el cifrado del mensaje 3 sea el que la red anunció (nadie puede bajarnos a uno más débil); protegido contra KRACK (una clave puesta no se reinicia); con las claves puestas se tira todo lo que llegue sin cifrar, alterado o repetido. Las redes WEP, WPA1/TKIP, WPA3 y de empresa se rechazan con un mensaje claro.
  - Pruebas (`make prueba-red`, también en CI): un punto de acceso falso hecho con Python (`pruebas/red/ap.py`, sin el código de MONE) se conecta y prueba ataques: tramas repetidas, alteradas y sin cifrar, mensaje 3 repetido, intento de bajar el cifrado, contraseña equivocada, redes que no se manejan y 4000 tramas rotas con AddressSanitizer. Las pruebas del cifrado de WPA2 van en `make prueba-cripto`.
  - Siguiente: los comandos `wifi buscar` y `wifi conectar`, y el controlador de las tarjetas wifi Intel.
- **Wifi, parte 2: el comando `wifi` y las redes guardadas.**
  - `wifi buscar` lista las redes (señal, seguridad y si está guardada), `wifi conectar <red>` pide la contraseña sin mostrarla, `wifi desconectar`, `wifi guardadas` y `wifi olvidar <red>` (solo administradores). Al arrancar, MONE se conecta sola a la red guardada que mejor se oiga, y vuelve a conectarse si se cae.
  - Las contraseñas no se guardan: se guarda solo la clave de cada red (la PMK de WPA2), en `/configuracion/wifi.txt`, que ningún programa puede leer. Con ella se entra a esa red, pero no se puede sacar la contraseña, que mucha gente repite en otros lados. Si una red rechaza la clave guardada, MONE espera 5 minutos antes de volver a probar.
  - Los nombres de red se muestran limpios (un nombre con caracteres raros no puede ensuciar la pantalla).
  - Pruebas: `make prueba-red` prueba el archivo de redes guardadas (ida y vuelta, líneas rotas y 20000 archivos al azar); la prueba de arranque revisa que `wifi` avise claro cuando no hay tarjeta.
  - Siguiente: el controlador de las tarjetas wifi Intel (hace falta probarlo en una laptop real).

Siguiente según el plan: más programas de Windows y, al final, MONE 0.1 en USB.

## Compilar y probar

Hace falta Linux (o WSL2 en Windows) con estas herramientas:

```sh
sudo apt install clang lld make git xorriso qemu-system-x86 ovmf python3 python3-pil python3-fonttools mtools dosfstools ntfs-3g gcc-mingw-w64-x86-64 gcc flex bison p7zip-full
```

Luego:

```sh
make deps      # descarga Limine, limine-protocol y flanterm
make wine      # descarga Wine 11.0 y compila sus DLL de Windows y cmd.exe (tarda unos minutos, solo la primera vez)
make 7zip      # descarga 7-Zip 26.00 de GitHub y comprueba su huella SHA-256
make           # compila el kernel y crea build/mone.iso
make disks     # crea discos de prueba FAT32 (MBR y GPT) y NTFS en build/ (NTFS usa sudo y ntfs-3g)
make run-bios  # arranca en QEMU con BIOS
make run-uefi  # arranca en QEMU con UEFI
make test      # arranca con BIOS, UEFI y 4 CPU/4 GiB; prueba procesos, teclado, consola, discos SATA y NVMe, FAT y NTFS, programas .exe, cmd, 7-Zip y la red
```

La ISO `build/mone.iso` también se puede grabar en un USB para probar en una PC real, y abre la consola de comandos de MONE. El teclado usa la distribución latinoamericana (ñ, tildes y AltGr).

## Estructura

| Carpeta | Contenido |
| --- | --- |
| `kernel/src/` | Código del kernel en C |
| `user/` | Programas de ejemplo en modo usuario y su biblioteca mínima |
| `kernel/linker.ld` | Cómo se coloca el kernel en memoria |
| `limine.conf` | Configuración del cargador de arranque |
| `user/win/` | Programas de Windows de prueba (`.exe`), compilados con MinGW |
| `user/sistema/` | DLL propias de MONE (`user32`, `gdi32`, `comdlg32`, `comctl32`, `shlwapi`, `shell32`, `oleaut32`, `ws2_32`, `winhttp`, `wininet`) |
| `scripts/wine-parches/` | Arreglos pequeños a programas de Wine |
| `fonts/` | MONE Letra, la letra del sistema (SIL OFL 1.1) |
| `scripts/` | Descarga de dependencias, compilación de Wine y prueba de arranque |
| `docs/` | Plan y documentación |

## Reglas para contribuir

- No se acepta código de quien haya visto código fuente filtrado de Microsoft, ni nada copiado de Windows.
- El nombre y el aspecto de MONE no imitan marcas ni logotipos de Windows.
- Las propuestas y los reportes se aceptan en español o en inglés.

## Licencia

MONE es software libre bajo la licencia **GPL-2.0-or-later** (ver [LICENSE](LICENSE)). Las bibliotecas de usuario que se añadan más adelante usarán **LGPL-2.1-or-later**, para que cualquier programa pueda ejecutarse sobre ellas. Las dependencias externas tienen sus propias licencias libres: Limine y limine-protocol (BSD-2-Clause y 0BSD), flanterm (BSD-2-Clause), Wine (**LGPL-2.1-or-later**) y 7-Zip (**LGPL-2.1-or-later**, con partes BSD-3-Clause y BSD-2-Clause; su licencia se copia al disco como `/programas/7za-licencia.txt` y `/programas/7-Zip/License.txt`). Las DLL propias de `user/sistema/` usan **LGPL-2.1-or-later**. MONE Letra (`fonts/`, basada en Liberation Sans y Liberation Serif de Red Hat) usa la **SIL Open Font License 1.1**; su licencia se copia al disco como `/sistema/letra-licencia.txt`. Para lo que no tiene MONE Letra (la consola, las letras de ancho fijo), se usa la letra de 8x16 puntos de flanterm (BSD-2-Clause, Copyright (C) 2022-2026 Mintsuki and contributors). Las DLL de Wine se compilan desde su código fuente público (`scripts/build-wine.sh`) y se copian al disco sin cambios (el Bloc de notas lleva un arreglo pequeño, en `scripts/wine-parches/`); quien distribuya un disco de MONE con ellas debe ofrecer también ese código fuente, como pide la LGPL.
