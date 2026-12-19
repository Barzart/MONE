/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Llamadas al sistema: la puerta entre los programas y el kernel.
 *
 * Convención (instrucción SYSCALL): número en rax, argumentos en rdi, rsi,
 * rdx, r10, r8 y r9; el resultado vuelve en rax. Se pierden rcx, r11 y los
 * registros que C no conserva. */
#ifndef MONE_SYSCALL_H
#define MONE_SYSCALL_H

#define SYS_EXIT   0  /* exit(código) */
#define SYS_WRITE  1  /* write(texto, bytes) -> bytes escritos o -1 */
#define SYS_SLEEP  2  /* sleep(milisegundos) */
#define SYS_GETPID 3  /* getpid() -> identificador del proceso */
#define SYS_YIELD  4  /* yield(): ceder el turno */
#define SYS_UPTIME 5  /* uptime() -> milisegundos desde el arranque */

/* Archivos. Los errores son números negativos (ver MONE_ERR_* en mone.h). */
#define SYS_OPEN   6  /* open(ruta, modo) -> descriptor */
#define SYS_READ   7  /* read(descriptor, buffer, bytes) -> bytes leídos (0 al final) */
#define SYS_FWRITE 8  /* fwrite(descriptor, datos, bytes) -> bytes escritos */
#define SYS_CLOSE  9  /* close(descriptor) */
#define SYS_SEEK   10 /* seek(descriptor, posición, desde: 0 inicio, 1 actual, 2 final) -> posición */
#define SYS_REMOVE 11 /* remove(ruta): archivo o carpeta vacía */
#define SYS_MKDIR  12 /* mkdir(ruta) */
#define SYS_RENAME 13 /* rename(origen, destino) */
#define SYS_FSIZE  14 /* fsize(descriptor) -> tamaño en bytes */

void syscall_init(void);

#endif
