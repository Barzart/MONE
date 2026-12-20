/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Candado corto: desactiva las interrupciones (así ningún cambio de hilo
 * corta a la mitad) y además toma un candado de verdad, para cuando MONE use
 * varios procesadores a la vez. No se puede dormir con él tomado. */
#ifndef MONE_SPINLOCK_H
#define MONE_SPINLOCK_H

#include <stdint.h>

struct spinlock {
    volatile uint32_t taken;
};

static inline uint64_t spin_lock(struct spinlock *l) {
    uint64_t flags;
    __asm__ volatile ("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    while (__atomic_exchange_n(&l->taken, 1, __ATOMIC_ACQUIRE) != 0) {
        while (l->taken != 0) __asm__ volatile ("pause");
    }
    return flags;
}

static inline void spin_unlock(struct spinlock *l, uint64_t flags) {
    __atomic_store_n(&l->taken, 0, __ATOMIC_RELEASE);
    if (flags & 0x200) __asm__ volatile ("sti" : : : "memory");
}

#endif
