/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Tabla global de descriptores (GDT) y segmento de estado de tarea (TSS). */
#ifndef MONE_GDT_H
#define MONE_GDT_H

#include <stdint.h>

/* Selectores. El orden sigue lo que esperan SYSCALL y SYSRET. */
#define GDT_KERNEL_CODE 0x08
#define GDT_KERNEL_DATA 0x10
#define GDT_USER_DATA   0x20
#define GDT_USER_CODE   0x28
#define GDT_TSS         0x30

/* Pilas de emergencia (IST) para excepciones que no pueden usar la pila actual. */
#define IST_DOUBLE_FAULT 1
#define IST_NMI          2

void gdt_init(void);

/* Pila que usa el procesador al pasar de modo usuario a modo kernel. */
void gdt_set_kernel_stack(uint64_t rsp0);

#endif
