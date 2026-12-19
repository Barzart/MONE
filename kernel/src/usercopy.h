/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Lectura y escritura segura de la memoria de un programa desde el kernel. */
#ifndef MONE_USERCOPY_H
#define MONE_USERCOPY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define USER_LIMIT 0x0000800000000000ULL

/* ¿Está [addr, addr+len) entero en la mitad del programa? */
static inline bool user_range_ok(uint64_t addr, uint64_t len) {
    return addr < USER_LIMIT && len <= USER_LIMIT - addr;
}

int user_copy(void *dst, const void *src, size_t n);

/* Devuelven false si la dirección no es del programa o no se puede usar. */
static inline bool copy_from_user(void *dst, uint64_t src, size_t n) {
    return n == 0 || (user_range_ok(src, n) && user_copy(dst, (const void *)src, n) == 0);
}
static inline bool copy_to_user(uint64_t dst, const void *src, size_t n) {
    return n == 0 || (user_range_ok(dst, n) && user_copy((void *)dst, src, n) == 0);
}
static inline bool get_user64(uint64_t addr, uint64_t *v) { return copy_from_user(v, addr, 8); }
static inline bool get_user32(uint64_t addr, uint32_t *v) { return copy_from_user(v, addr, 4); }
static inline bool put_user64(uint64_t addr, uint64_t v) { return copy_to_user(addr, &v, 8); }
static inline bool put_user32(uint64_t addr, uint32_t v) { return copy_to_user(addr, &v, 4); }

/* Lo usa el manejador de excepciones: si la falla ocurrió dentro de una
 * copia, cambia rip para que la copia devuelva error. */
bool usercopy_fixup(uint64_t *rip);

#endif
