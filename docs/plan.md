# MONE: plan inicial del sistema operativo

Copia del 18 de diciembre de 2026. La versión viva del plan está en el documento compartido del proyecto; esta copia puede quedar desactualizada.

## Resumen

MONE será un sistema operativo libre, escrito desde cero, cuyo objetivo principal es ejecutar programas de Windows en PCs viejas y nuevas. La recomendación central es construir nuestro propio kernel y arranque, pero **reutilizar Wine** para las bibliotecas Win32 (user32, gdi32, kernel32 en modo usuario) en vez de reescribirlas: es la única forma realista de lograr compatibilidad con programas reales en años, no décadas.

El primer hito es pequeño y medible: un kernel en C que arranca en QEMU por BIOS y por UEFI y escribe “Hola, MONE” en pantalla. Esto toma de 2 a 6 semanas a una persona con experiencia en C.

### Supuestos (por confirmar)

- **S1.** “PCs viejas” significa x86 de 64 bits (aprox. 2008 en adelante) con al menos 2 GB de RAM. Soportar 32 bits duplica el trabajo; se deja para después.
- **S2.** “Compatibilidad” se mide primero con programas de escritorio clásicos (Bloc de notas, 7-Zip, programas Win32 sencillos), no con juegos modernos, antitrampas ni controladores de Windows.
- **S3.** El equipo inicial es pequeño (1 a 3 personas voluntarias), sin presupuesto.
- **S4.** Arturo acepta código con licencia LGPL/GPL de otros proyectos, lo cual condiciona la licencia de MONE (ver Licencia).
- **S5.** Las cifras de tiempo de cada etapa son estimaciones para un equipo así; no están medidas.

## Arquitectura propuesta

MONE se organiza en cuatro capas: arranque, kernel propio, una “personalidad NT” que imita las llamadas internas de Windows, y las bibliotecas Win32 tomadas de Wine. Los programas de Windows nunca hablan con el kernel directamente: llaman a kernel32/user32, estas llaman a ntdll, y ntdll es la única pieza que conoce a nuestro kernel.

### Arranque (BIOS y UEFI)

- Usar el cargador libre **Limine**, que arranca el mismo kernel x86-64 desde BIOS antiguas y desde UEFI modernas. Así cubrimos PCs viejas y nuevas sin escribir dos cargadores.
- El kernel recibe de Limine el mapa de memoria, el framebuffer (VESA en BIOS, GOP en UEFI) y las tablas ACPI.
- Escribir un cargador propio queda para mucho después, solo si hace falta.

### Kernel

- **Tipo:** monolítico modular, como el de Windows NT en la práctica. Es más simple de depurar que un microkernel y suficiente para el objetivo.
- **Plataforma:** x86-64 únicamente al principio (supuesto S1).
- **Piezas:** interrupciones y excepciones, memoria física y virtual con paginación, planificador con procesos e hilos, llamadas al sistema, sistema de archivos virtual (VFS) y modelo de controladores propio.
- **Modelo de objetos al estilo NT:** handles, eventos, mutex, secciones de memoria y espera múltiple (WaitForMultipleObjects) nativos en el kernel. Esto hace que la capa de compatibilidad sea fina y rápida, en lugar de emularlo encima de otra cosa.
- **Controladores:** propios y sencillos, en este orden: framebuffer, teclado y ratón PS/2, temporizador, AHCI (discos SATA), NVMe, USB (xHCI y EHCI), red (Intel e1000 y virtio). Los controladores .sys de Windows quedan **fuera de alcance**: requieren reimplementar el modelo de controladores de Windows, que es lo que más le ha costado a ReactOS.

### Capa de compatibilidad Win32/NT

- **Cargador PE:** el kernel carga archivos .exe y .dll en formato PE de 32 y 64 bits.
- **ntdll propio de MONE:** implementa las funciones Nt\* (NtCreateFile, NtWaitForSingleObject, etc.) llamando a nuestras llamadas al sistema.
- **Bibliotecas Win32 de Wine:** kernel32, user32, gdi32, advapi32, comctl32, shell32 y cientos más se compilan desde el código de Wine sin cambios o con cambios mínimos. Wine ya separa estas DLL (formato PE) de su parte que habla con Unix; MONE sustituye esa parte por la suya.
- **Gráficos:** un controlador de pantalla propio para Wine (equivalente a los que Wine tiene para X11 o Wayland) que dibuja en el framebuffer de MONE. Más adelante, aceleración 3D.
- **Programas de 32 bits:** vía WoW64, el mismo mecanismo que usa Windows de 64 bits y que Wine 11 completa.
- **Escritorio:** al principio, el explorer.exe de Wine; después, una barra de tareas y un menú de inicio propios de MONE.

El diagrama de abajo resume cómo encajan las capas y qué parte es propia y cuál se reutiliza.

```
Programas de Windows (.exe de 32 y 64 bits)       sin cambios
        |
DLL Win32 de Wine (kernel32, user32, gdi32...)    reutilizado
        |
ntdll de MONE + controlador de pantalla           PROPIO
        |
Kernel MONE (C, x86-64)                           PROPIO
        |
Cargador Limine (BIOS y UEFI)                     reutilizado
        |
PC vieja (BIOS) o nueva (UEFI)
```

Todo el trabajo original se concentra en dos capas: ntdll y el kernel.

## Etapas

Cada etapa termina en una prueba que cualquiera puede repetir en QEMU. Los plazos suponen 1 a 3 voluntarios (S3 y S5) y son orientativos: el total hasta ejecutar programas gráficos de Windows es de 2 a 4 años.

1. **Preparación (1 a 2 semanas).** Repositorio, licencia, compilador cruzado, script que arranca QEMU y pruebas automáticas en GitHub Actions.
2. **Hito 1: “Hola, MONE” (2 a 6 semanas).** Kernel en C que arranca con Limine en QEMU por BIOS y por UEFI (con OVMF), escribe “Hola, MONE” en pantalla y en el puerto serie. Prueba: la integración continua arranca ambas variantes y busca el texto en la salida serie.
3. **Kernel básico (2 a 4 meses).** Interrupciones, paginación, gestor de memoria, temporizador, teclado, hilos, procesos en modo usuario y primeras llamadas al sistema. Prueba: dos programas de usuario se ejecutan a la vez sin romper el kernel.
4. **Discos y archivos (2 a 3 meses).** AHCI, NVMe, VFS, FAT32 (lectura y escritura) y NTFS de solo lectura. Prueba: listar y leer archivos de una imagen de disco.
5. **Hito 2: primer .exe (1 a 2 meses).** Cargador PE y ntdll mínimo. Prueba: un hello.exe de consola, compilado con MinGW, imprime texto en MONE.
6. **Integrar Wine (6 a 12 meses).** Compilar las DLL de Wine para MONE y escribir el controlador de pantalla. Prueba: el Bloc de notas de Wine abre una ventana, se escribe y se guarda un archivo.
7. **Escritorio y hardware real (6 a 12 meses).** Barra de tareas, USB, red, sonido, instalador y arranque en 3 PCs de prueba (una con BIOS de 2010, una con UEFI reciente, una portátil).
8. **Versión 0.1 pública.** Lista de programas de Windows probados y su estado, publicada en el sitio del proyecto.

Después de la versión 0.1 viene la **etapa 9: lenguaje de scripts propio de MONE** (ver su sección más abajo). El kernel y el sistema siguen escritos en C.

## Herramientas y lenguaje

El lenguaje recomendado es **C (estándar C17) con un poco de ensamblador x86-64**. Wine y ReactOS están escritos en C, así que compartir código y atraer voluntarios es más fácil, y casi toda la documentación de desarrollo de sistemas operativos usa C.

Rust es la alternativa seria: evita muchos errores de memoria en el kernel, pero complica mezclarlo con el código C de Wine y reduce el número de colaboradores posibles. Se puede introducir más adelante en controladores nuevos.

| Herramienta | Para qué |
| --- | --- |
| GCC o Clang como compilador cruzado (x86\_64-elf) | Compilar el kernel |
| NASM | Ensamblador para el código de arranque e interrupciones |
| Limine | Cargador de arranque BIOS y UEFI |
| QEMU + OVMF | Probar en máquina virtual, con BIOS y con UEFI |
| GDB | Depurar el kernel conectado a QEMU |
| MinGW-w64 | Compilar programas .exe de prueba |
| Meson o Make | Sistema de construcción |
| GitHub + GitHub Actions | Código, revisiones y pruebas automáticas en cada cambio |

Todo funciona en Linux; desde Windows se puede usar WSL2.

## Licencia

Se sugiere una licencia doble por capas, elegida para poder reutilizar código de Wine y ReactOS:

- **Kernel y controladores: GPL-2.0-or-later.** Es la licencia principal de ReactOS, así que su código se puede reutilizar, y obliga a que cualquier versión modificada de MONE siga siendo libre.
- **Bibliotecas de usuario (ntdll y DLL): LGPL-2.1-or-later.** Es la licencia de Wine. Permite que programas comerciales o cerrados se ejecuten sobre MONE, que es justamente el objetivo.

Una licencia permisiva (MIT o Apache-2.0) atraería a empresas, pero impediría copiar código de Wine y ReactOS, lo que contradice la recomendación de este plan.

**Regla de código limpio:** nadie que haya visto código fuente filtrado de Microsoft puede contribuir, y no se copia nada de Windows. Wine y ReactOS aplican esta misma regla para protegerse legalmente. El nombre y el aspecto tampoco deben imitar marcas ni logotipos de Windows.

## Comparación con ReactOS y Wine

La verdad incómoda: ReactOS ya es exactamente “un Windows libre desde cero”, lleva unos 28 años en desarrollo y todavía se considera alfa. Un proyecto nuevo con pocas personas no lo alcanzará en compatibilidad en menos de una década. MONE solo tiene sentido si aporta algo distinto, y este plan propone que sea: **64 bits primero, kernel moderno y Wine como base de compatibilidad**, en lugar de reimplementar Windows pieza por pieza.

|  | ReactOS | Wine | MONE (propuesta) |
| --- | --- | --- | --- |
| Qué es | Sistema operativo completo que reimplementa Windows NT, kernel incluido | Capa que ejecuta programas de Windows sobre Linux, macOS y FreeBSD | Sistema operativo propio con capa de compatibilidad basada en Wine |
| Estado (dic. 2026) | Alfa. Versión 0.4.16, publicada en agosto de 2026, con instalador gráfico nuevo | Maduro. Wine 11.0 (enero de 2026) completó WoW64 para programas de 32 bits | Plan, sin código |
| Compatibilidad con programas | Media, enfocada en la era Windows XP/2003 | La mejor fuera de Windows: miles de programas y juegos | Heredaría la de Wine una vez integrada |
| Controladores de Windows (.sys) | Sí, es uno de sus objetivos | No | No (fuera de alcance) |
| Licencia | GPL-2.0-or-later (mayoría del código) | LGPL-2.1-or-later | GPL + LGPL (ver Licencia) |
| Lenguaje | C y C++ | C | C |

### ¿Contribuir o reutilizar?

- **Reutilizar Wine: sí, y es la decisión más importante del plan.** Sus DLL Win32 representan décadas de trabajo. ReactOS también las reutiliza.
- **Reutilizar ReactOS: en partes concretas.** Por ejemplo, su controlador NTFS, su documentación del comportamiento interno de NT o piezas de su shell. Su kernel no, porque está muy atado a la arquitectura de NT de 32 bits.
- **Contribuir arriba:** cada arreglo que MONE haga en código de Wine debería enviarse a Wine. Así no cargamos con una copia modificada que envejece.
- **Alternativa honesta:** si lo que más importa es que la comunidad tenga un Windows libre pronto, contribuir directamente a ReactOS da más resultado por hora de trabajo que empezar MONE. Conviene decidirlo antes de escribir código.

## Lenguaje de scripts de MONE (etapa futura)

MONE tendrá su propio lenguaje de scripts para automatizar el sistema, con el mismo papel que PowerShell en Windows. Su nombre provisional es **MoneScript**. No sustituye a C: sirve para tareas del usuario y del administrador, no para escribir el kernel.

### Primer diseño

- **Comandos verbo-sustantivo** fáciles de adivinar: `Obtener-Proceso`, `Copiar-Archivo`, `Detener-Servicio`.
- **Palabras clave en español con equivalentes en inglés** (`si`/`if`, `para`/`for`, `funcion`/`function`), para que sea natural a la comunidad hispanohablante sin cerrar la puerta al resto. Esto es un supuesto (S6) por confirmar.
- **Tuberías de objetos:** `|` pasa objetos con propiedades, no solo texto, así se puede filtrar y ordenar sin cortar cadenas.
- **Tipos dinámicos** con anotaciones opcionales (`[numero]`, `[texto]`) para detectar errores antes de ejecutar.
- **Acceso a Windows:** puede llamar funciones de las DLL Win32 y ejecutar cualquier .exe, así los scripts sirven también para programas de Windows.
- **Implementación:** intérprete en C que compila a bytecode, con consola interactiva propia. Se puede empezar en cuanto MONE ejecute programas de consola (etapa 5), probando antes el intérprete en Linux o Windows.

Ejemplo de cómo se vería:

```
# Cerrar los procesos que usan más de 500 MB
Obtener-Proceso | donde { $_.Memoria -gt 500MB } | Detener-Proceso

funcion Saludar([texto] $nombre) {
    si ($nombre -eq "") { $nombre = "mundo" }
    Escribir "Hola, $nombre"
}
```

### Plan de la etapa

1. Escribir la especificación: gramática, tipos y la lista de los primeros 30 comandos (1 mes).
2. Intérprete mínimo con variables, funciones, condiciones y bucles (2 a 3 meses).
3. Tuberías de objetos y comandos del sistema de archivos y procesos (2 a 3 meses).
4. Llamadas a DLL Win32 y consola interactiva con autocompletado (2 a 3 meses).

## Decisiones pendientes

- [x] Confirmar los supuestos S1 a S5, sobre todo si se aceptan PCs de solo 32 bits.
- [x] Elegir entre empezar MONE o contribuir a ReactOS (ver Comparación).
- [ ] Confirmar C como lenguaje y la licencia GPL + LGPL.
- [x] Aprobar el Hito 1 como primer trabajo de código.

## Fuentes

- [ReactOS 0.4.16 publicado (Phoronix)](https://phoronix.com/news/ReactOS-0.4.16-Released)
- [Wine 11.0 completa la arquitectura WoW64 (heise)](https://heise.de/-11140791)
- [Wine 11 publicado, enero de 2026 (Help Net Security)](https://www.helpnetsecurity.com/2026/01/14/wine-11-released/)
- Las licencias de ReactOS y Wine, y la descripción de Limine, son de conocimiento general del autor y conviene verificarlas en sus sitios oficiales.
