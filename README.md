# MONE

MONE es un sistema operativo libre y gratuito para la comunidad, escrito desde cero, cuyo objetivo es ejecutar programas de Windows en PCs viejas y nuevas.

El plan completo (arquitectura, etapas, herramientas, licencia y comparación con ReactOS y Wine) está en [docs/plan.md](docs/plan.md).

## Estado

- **Hito 1 completado:** el kernel arranca con el cargador Limine tanto con BIOS como con UEFI.
- **Etapa 3, primera parte:** tablas del procesador (GDT, TSS, IDT), excepciones con informe de error, memoria física, tablas de páginas propias, montículo del kernel (`kmalloc`), ACPI, APIC local y de E/S, temporizador a 100 Hz y teclado PS/2 en distribución latinoamericana. Al arrancar muestra una línea de comandos que repite lo que se escribe.

Siguiente paso: hilos, planificador, procesos en modo usuario y llamadas al sistema.

## Compilar y probar

Hace falta Linux (o WSL2 en Windows) con estas herramientas:

```sh
sudo apt install clang lld make git xorriso qemu-system-x86 ovmf python3
```

Luego:

```sh
make deps      # descarga Limine, limine-protocol y flanterm
make           # compila el kernel y crea build/mone.iso
make run-bios  # arranca en QEMU con BIOS
make run-uefi  # arranca en QEMU con UEFI
make test      # arranca con BIOS, UEFI y 4 CPU/4 GiB y prueba el teclado (ñ, tilde y @)
```

La ISO `build/mone.iso` también se puede grabar en un USB para probar en una PC real, aunque por ahora solo muestra la información de arranque y repite lo que se escribe. El teclado usa la distribución latinoamericana (ñ, tildes y AltGr).

## Estructura

| Carpeta | Contenido |
| --- | --- |
| `kernel/src/` | Código del kernel en C |
| `kernel/linker.ld` | Cómo se coloca el kernel en memoria |
| `limine.conf` | Configuración del cargador de arranque |
| `scripts/` | Descarga de dependencias y prueba de arranque |
| `docs/` | Plan y documentación |

## Reglas para contribuir

- No se acepta código de quien haya visto código fuente filtrado de Microsoft, ni nada copiado de Windows.
- El nombre y el aspecto de MONE no imitan marcas ni logotipos de Windows.

## Licencia

MONE es software libre bajo la licencia **GPL-2.0-or-later** (ver [LICENSE](LICENSE)). Las bibliotecas de usuario que se añadan más adelante usarán **LGPL-2.1-or-later**, para que cualquier programa pueda ejecutarse sobre ellas. Las dependencias externas tienen sus propias licencias libres: Limine y limine-protocol (BSD-2-Clause y 0BSD) y flanterm (BSD-2-Clause).
