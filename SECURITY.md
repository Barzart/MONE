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
- Cada programa tiene su propia memoria, y solo puede tocar sus propias ventanas.

Todavía no hay usuarios con contraseña ni aislamiento de apps: vienen en la
etapa 7b (ver el plan). MONE es un proyecto joven: no lo uses todavía para
datos importantes.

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
- Each program has its own memory and can only touch its own windows.

There are no users with passwords or app isolation yet: they come in stage 7b
(see the plan). MONE is a young project: do not use it for important data yet.
