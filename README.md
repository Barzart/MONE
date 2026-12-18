# MONE

MONE es un sistema operativo libre y gratuito para la comunidad, escrito desde cero, cuyo objetivo es ejecutar programas de Windows en PCs viejas y nuevas.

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

Con esto la etapa 4 del plan está completa. Siguiente: **Hito 2, el primer .exe** (cargador PE y un ntdll mínimo para que un programa de consola de Windows imprima texto en MONE).

## Compilar y probar

Hace falta Linux (o WSL2 en Windows) con estas herramientas:

```sh
sudo apt install clang lld make git xorriso qemu-system-x86 ovmf python3 mtools dosfstools ntfs-3g
```

Luego:

```sh
make deps      # descarga Limine, limine-protocol y flanterm
make           # compila el kernel y crea build/mone.iso
make disks     # crea discos de prueba FAT32 (MBR y GPT) y NTFS en build/ (NTFS usa sudo y ntfs-3g)
make run-bios  # arranca en QEMU con BIOS
make run-uefi  # arranca en QEMU con UEFI
make test      # arranca con BIOS, UEFI y 4 CPU/4 GiB; prueba procesos, teclado, consola, discos SATA y NVMe, FAT y NTFS
```

La ISO `build/mone.iso` también se puede grabar en un USB para probar en una PC real, y abre la consola de comandos de MONE. El teclado usa la distribución latinoamericana (ñ, tildes y AltGr).

## Estructura

| Carpeta | Contenido |
| --- | --- |
| `kernel/src/` | Código del kernel en C |
| `user/` | Programas de ejemplo en modo usuario y su biblioteca mínima |
| `kernel/linker.ld` | Cómo se coloca el kernel en memoria |
| `limine.conf` | Configuración del cargador de arranque |
| `scripts/` | Descarga de dependencias y prueba de arranque |
| `docs/` | Plan y documentación |

## Reglas para contribuir

- No se acepta código de quien haya visto código fuente filtrado de Microsoft, ni nada copiado de Windows.
- El nombre y el aspecto de MONE no imitan marcas ni logotipos de Windows.

## Licencia

MONE es software libre bajo la licencia **GPL-2.0-or-later** (ver [LICENSE](LICENSE)). Las bibliotecas de usuario que se añadan más adelante usarán **LGPL-2.1-or-later**, para que cualquier programa pueda ejecutarse sobre ellas. Las dependencias externas tienen sus propias licencias libres: Limine y limine-protocol (BSD-2-Clause y 0BSD) y flanterm (BSD-2-Clause).
