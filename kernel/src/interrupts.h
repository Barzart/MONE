/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Tabla de interrupciones (IDT), excepciones del procesador y manejadores. */
#ifndef MONE_INTERRUPTS_H
#define MONE_INTERRUPTS_H

#include <stdint.h>

/* Registros guardados por isr.S, en el orden en que quedan en la pila. */
struct interrupt_frame {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector;
    uint64_t error_code;
    uint64_t rip, cs, rflags, rsp, ss;
};

/* Vectores de las interrupciones de hardware. */
#define VECTOR_TIMER    32
#define VECTOR_KEYBOARD 33
#define VECTOR_MOUSE    34
#define VECTOR_SPURIOUS 0xff

typedef void (*interrupt_handler)(struct interrupt_frame *frame);

void idt_init(void);

/* Registra un manejador para un vector (32 a 255). */
void interrupt_register(uint8_t vector, interrupt_handler handler);

#endif
