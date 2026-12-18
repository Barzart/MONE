/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Montículo del kernel: reserva de memoria de tamaño variable. */
#ifndef MONE_HEAP_H
#define MONE_HEAP_H

#include <stddef.h>
#include <stdint.h>

void heap_init(void);

void *kmalloc(size_t size);
void *kzalloc(size_t size);
void kfree(void *ptr);

/* Bytes que el montículo tiene pedidos al gestor de páginas. */
uint64_t heap_size(void);

#endif
