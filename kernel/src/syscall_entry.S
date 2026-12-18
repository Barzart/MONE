/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Entrada de la instrucción SYSCALL.
 *
 * Al llegar aquí seguimos en la pila del programa. Con swapgs se accede a
 * cpu_local para guardar esa pila y tomar la del kernel; enseguida se
 * deshace el swapgs, así el kernel siempre corre con el mismo GS y un cambio
 * de hilo a mitad de una llamada no lo desordena. */

    .text
    .globl syscall_entry
syscall_entry:
    swapgs
    movq %rsp, %gs:8
    movq %gs:0, %rsp
    pushq %gs:8          /* Pila del programa. */
    swapgs
    pushq %r11           /* RFLAGS del programa. */
    pushq %rcx           /* Dirección de retorno. */
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $8, %rsp        /* Alinear la pila a 16 bytes para C. */
    sti

    /* syscall_dispatch(número, a1, a2, a3, a4, a5) */
    movq %r8, %r9
    movq %r10, %r8
    movq %rdx, %rcx
    movq %rsi, %rdx
    movq %rdi, %rsi
    movq %rax, %rdi
    call syscall_dispatch

    cli
    addq $8, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    popq %rcx
    popq %r11
    popq %rsp
    sysretq

    .section .note.GNU-stack, "", @progbits
