/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Gestor de memoria física: reparte páginas de 4 KiB de la RAM libre. */
#ifndef MONE_PMM_H
#define MONE_PMM_H

#include <stdint.h>

#define PAGE_SIZE 4096ULL

struct limine_memmap_response;

/* Desplazamiento del mapa directo: virtual = física + hhdm_offset. */
extern uint64_t hhdm_offset;

static inline void *phys_to_virt(uint64_t phys) {
    return (void *)(phys + hhdm_offset);
}

static inline uint64_t virt_to_phys_hhdm(const void *virt) {
    return (uint64_t)virt - hhdm_offset;
}

void pmm_init(struct limine_memmap_response *memmap, uint64_t hhdm);

/* Devuelve la dirección física de una página libre puesta a cero, o 0 si no queda memoria. */
uint64_t pmm_alloc_page(void);
void pmm_free_page(uint64_t phys);
/* count páginas seguidas, todas por debajo de limit (para tarjetas que solo
 * entienden direcciones de 32 bits). 0 si no hay. */
uint64_t pmm_alloc_contiguous(uint64_t count, uint64_t limit);

uint64_t pmm_total_pages(void);
uint64_t pmm_free_pages(void);

#endif
