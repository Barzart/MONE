# MONE

MONE es un sistema operativo libre y gratuito para la comunidad, escrito desde cero, cuyo objetivo es ejecutar programas de Windows en PCs viejas y nuevas.

El plan completo (arquitectura, etapas, herramientas, licencia y comparación con ReactOS y Wine) está en [docs/plan.md](docs/plan.md).

## Estado

**Hito 1 completado:** el kernel arranca con el cargador Limine en QEMU, tanto con BIOS como con UEFI, y escribe "Hola, MONE" en la pantalla y en el puerto serie.

Siguiente etapa: kernel básico (interrupciones, memoria, hilos y procesos).

## Compilar y probar

Hace falta Linux (o WSL2 en Windows) con estas herramientas:

```sh
sudo apt install clang lld make git xorriso qemu-system-x86 ovmf
```

Luego:

```sh
make deps      # descarga Limine, limine-protocol y flanterm
make           # compila el kernel y crea build/mone.iso
make run-bios  # arranca en QEMU con BIOS
make run-uefi  # arranca en QEMU con UEFI
make test      # prueba automática de ambos arranques
```

La ISO `build/mone.iso` también se puede grabar en un USB para probar en una PC real, aunque por ahora solo muestra el mensaje de bienvenida.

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

Pendiente de confirmar. La propuesta es GPL-2.0-or-later para el kernel y LGPL-2.1-or-later para las bibliotecas de usuario (ver el plan). Las dependencias externas tienen sus propias licencias libres: Limine y limine-protocol (BSD-2-Clause y 0BSD) y flanterm (BSD-2-Clause).
