/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Cargador de ejecutables ELF de 64 bits. */
#ifndef MONE_ELF_H
#define MONE_ELF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Copia los segmentos del programa en el espacio indicado y devuelve su
 * punto de entrada. Solo acepta direcciones de la mitad de usuario. */
bool elf_load(uint64_t space, const void *data, size_t size, uint64_t *entry);

#endif
