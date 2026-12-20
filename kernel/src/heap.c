/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Asignador de primer ajuste con lista ordenada por dirección y fusión de
 * bloques libres vecinos. Crece pidiendo páginas físicas y mapeándolas en
 * una zona virtual reservada. Es sencillo a propósito; se reemplazará por
 * uno con tamaños fijos cuando el rendimiento importe. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "console.h"
#include "heap.h"
#include "spinlock.h"
#include "pmm.h"
#include "vmm.h"

void *memset(void *dest, int c, size_t n);

#define HEAP_BASE     0xffffc00000000000ULL
#define HEAP_LIMIT    0xffffc00040000000ULL /* 1 GiB como máximo, por ahora. */
#define HEAP_GROW_MIN (64 * 1024)
#define ALIGNMENT     16
#define MAGIC_USED    0x4d4f4e4555534544ULL /* "MONEUSED" */
#define MAGIC_FREE    0x4d4f4e4546524545ULL /* "MONEFREE" */

struct block {
    uint64_t magic;
    size_t size; /* Tamaño total del bloque, cabecera incluida. */
    struct block *next;
    struct block *prev;
};

#define HEADER_SIZE ((sizeof(struct block) + ALIGNMENT - 1) & ~(size_t)(ALIGNMENT - 1))
#define MIN_SPLIT   (HEADER_SIZE + 32)

static struct block *first;
static struct block *last;
static uint64_t heap_end = HEAP_BASE;

static bool grow(size_t needed) {
    size_t bytes = needed < HEAP_GROW_MIN ? HEAP_GROW_MIN : needed;
    bytes = (bytes + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    if (heap_end + bytes > HEAP_LIMIT) {
        return false;
    }

    uint64_t start = heap_end;
    for (uint64_t off = 0; off < bytes; off += PAGE_SIZE) {
        uint64_t phys = pmm_alloc_page();
        if (phys == 0) {
            /* Devolver lo que ya se había tomado en esta ampliación. */
            for (uint64_t undo = 0; undo < off; undo += PAGE_SIZE) {
                pmm_free_page(vmm_translate(start + undo));
                vmm_unmap_page(start + undo);
            }
            return false;
        }
        vmm_map_page(start + off, phys, VMM_WRITE | VMM_NO_EXEC, VMM_CACHE_WRITE_BACK);
    }
    heap_end += bytes;

    if (last != NULL && last->magic == MAGIC_FREE
     && (uint64_t)last + last->size == start) {
        last->size += bytes;
        return true;
    }

    struct block *b = (struct block *)start;
    b->magic = MAGIC_FREE;
    b->size = bytes;
    b->next = NULL;
    b->prev = last;
    if (last != NULL) {
        last->next = b;
    } else {
        first = b;
    }
    last = b;
    return true;
}

void heap_init(void) {
    if (!grow(HEAP_GROW_MIN)) {
        kpanic("no se pudo crear el monticulo del kernel");
    }
}

/* Un solo hilo (y procesador) a la vez dentro del montículo. */
static struct spinlock heap_lock;

static void *kmalloc_locked(size_t size);

void *kmalloc(size_t size) {
    uint64_t flags = spin_lock(&heap_lock);
    void *p = kmalloc_locked(size);
    spin_unlock(&heap_lock, flags);
    return p;
}

static void *kmalloc_locked(size_t size) {
    if (size == 0) {
        return NULL;
    }
    size_t total = HEADER_SIZE + ((size + ALIGNMENT - 1) & ~(size_t)(ALIGNMENT - 1));

    for (int attempt = 0; attempt < 2; attempt++) {
        for (struct block *b = first; b != NULL; b = b->next) {
            if (b->magic != MAGIC_FREE || b->size < total) {
                continue;
            }
            if (b->size - total >= MIN_SPLIT) {
                struct block *rest = (struct block *)((uint8_t *)b + total);
                rest->magic = MAGIC_FREE;
                rest->size = b->size - total;
                rest->next = b->next;
                rest->prev = b;
                if (b->next != NULL) {
                    b->next->prev = rest;
                } else {
                    last = rest;
                }
                b->next = rest;
                b->size = total;
            }
            b->magic = MAGIC_USED;
            return (uint8_t *)b + HEADER_SIZE;
        }
        if (!grow(total)) {
            return NULL;
        }
    }
    return NULL;
}

void *kzalloc(size_t size) {
    void *p = kmalloc(size);
    if (p != NULL) {
        memset(p, 0, size);
    }
    return p;
}

static void merge_with_next(struct block *b) {
    struct block *n = b->next;
    if (n == NULL || n->magic != MAGIC_FREE || (uint8_t *)b + b->size != (uint8_t *)n) {
        return;
    }
    b->size += n->size;
    b->next = n->next;
    if (n->next != NULL) {
        n->next->prev = b;
    } else {
        last = b;
    }
    n->magic = 0;
}

void kfree(void *ptr) {
    if (ptr == NULL) {
        return;
    }
    struct block *b = (struct block *)((uint8_t *)ptr - HEADER_SIZE);
    uint64_t flags = spin_lock(&heap_lock);
    if (b->magic != MAGIC_USED) {
        spin_unlock(&heap_lock, flags);
        kpanic("kfree con un puntero invalido o liberado dos veces: %p", ptr);
    }
    b->magic = MAGIC_FREE;
    merge_with_next(b);
    if (b->prev != NULL && b->prev->magic == MAGIC_FREE) {
        merge_with_next(b->prev);
    }
    spin_unlock(&heap_lock, flags);
}

uint64_t heap_size(void) {
    return heap_end - HEAP_BASE;
}
