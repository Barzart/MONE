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

void syscall_init(void);

#endif
