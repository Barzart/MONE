/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copias entre el kernel y la memoria de un programa.
 *
 * user_copy(dst, src, n) copia con rep movsb. Si una de las páginas del
 * programa no está (o es de solo lectura), la falla de página ocurre aquí
 * dentro y el manejador de excepciones salta a user_copy_fault, que devuelve
 * -1 en lugar de detener el sistema. Quien llama comprueba antes que las
 * direcciones del programa están en su mitad del espacio de memoria.
 *
 * Con SMAP activa (security.c), el kernel no puede tocar la memoria de los
 * programas: stac la abre solo durante la copia y clac la vuelve a cerrar. */

    .text
    .globl user_copy, user_copy_start, user_copy_end, user_copy_fault
user_copy:
    movq %rdx, %rcx
    testb $1, smap_active(%rip)
    jz 1f
    stac
1:
user_copy_start:
    rep movsb
user_copy_end:
    xorl %eax, %eax
    jmp 2f
user_copy_fault:
    movl $-1, %eax
2:
    testb $1, smap_active(%rip)
    jz 3f
    clac
3:
    ret

    .section .note.GNU-stack, "", @progbits
