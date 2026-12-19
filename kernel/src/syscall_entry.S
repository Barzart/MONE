/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Entrada de la instrucción SYSCALL.
 *
 * Al llegar aquí seguimos en la pila del programa. Con swapgs se accede a
 * cpu_local para guardar esa pila y tomar la del kernel; enseguida se
 * deshace el swapgs, así el kernel siempre corre con el mismo GS y un cambio
 * de hilo a mitad de una llamada no lo desordena.
 *
 * Se guardan todos los registros del programa con la misma forma que deja
 * una interrupción (struct interrupt_frame). Así una llamada puede leer o
 * cambiar cualquiera de ellos (NtContinue cambia todos) y la vuelta es
 * siempre con iretq. */

#define USER_DATA 0x23   /* GDT_USER_DATA | 3 */
#define USER_CODE 0x2b   /* GDT_USER_CODE | 3 */

    .text
    .globl syscall_entry
syscall_entry:
    swapgs
    movq %rsp, %gs:8
    movq %gs:0, %rsp
    pushq $USER_DATA     /* ss */
    pushq %gs:8          /* rsp */
    swapgs
    pushq %r11           /* rflags */
    pushq $USER_CODE     /* cs */
    pushq %rcx           /* rip */
    pushq $0             /* error_code */
    pushq $0x100         /* vector: marca de llamada al sistema */
    cld
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rsi
    pushq %rdi
    pushq %rbp
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, %rdi
    sti
    call syscall_dispatch
    .globl syscall_return
syscall_return:
    cli
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rbp
    popq %rdi
    popq %rsi
    popq %rdx
    popq %rcx
    popq %rbx
    popq %rax
    addq $16, %rsp
    iretq

    .section .note.GNU-stack, "", @progbits
