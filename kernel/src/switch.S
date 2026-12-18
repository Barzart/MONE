/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Cambio de contexto entre hilos del kernel.
 *
 * switch_context(uint64_t *old_rsp, uint64_t new_rsp): guarda los registros
 * que C exige conservar en la pila actual, apunta la pila nueva y los
 * recupera de ella. Al hacer "ret" se continúa donde el otro hilo lo dejó. */

    .text
    .globl switch_context
switch_context:
    pushq %rbx
    pushq %rbp
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, (%rdi)
    movq %rsi, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbp
    popq %rbx
    ret

/* Primer código que ejecuta un hilo nuevo: r12 = función, r13 = argumento. */
    .globl thread_start
thread_start:
    sti
    movq %r13, %rdi
    call *%r12
    call thread_exit
    ud2

    .section .note.GNU-stack, "", @progbits
