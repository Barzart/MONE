/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copias entre el kernel y la memoria de un programa.
 *
 * user_copy(dst, src, n) copia con rep movsb. Si una de las páginas del
 * programa no está (o es de solo lectura), la falla de página ocurre aquí
 * dentro y el manejador de excepciones salta a user_copy_fault, que devuelve
 * -1 en lugar de detener el sistema. Quien llama comprueba antes que las
 * direcciones del programa están en su mitad del espacio de memoria. */

    .text
    .globl user_copy, user_copy_start, user_copy_end, user_copy_fault
user_copy:
user_copy_start:
    movq %rdx, %rcx
    rep movsb
    xorl %eax, %eax
    ret
user_copy_end:
user_copy_fault:
    movl $-1, %eax
    ret

    .section .note.GNU-stack, "", @progbits
