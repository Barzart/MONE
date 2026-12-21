/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <limine.h>
#include "console.h"
#include "pmm.h"
#include "spinlock.h"

void *memset(void *dest, int c, size_t n);

uint64_t hhdm_offset;

/* Un bit por página física: 1 = ocupada, 0 = libre. */
static uint8_t *bitmap;
static uint64_t bitmap_pages;   /* Páginas que cubre el mapa de bits. */
static uint64_t total_usable;
static uint64_t free_count;
static uint64_t search_hint;

/* El primer MiB queda reservado para usos futuros (arranque de otros núcleos). */
#define LOW_MEMORY_LIMIT 0x100000ULL

static inline void bit_set(uint64_t page) {
    bitmap[page / 8] |= (uint8_t)(1u << (page % 8));
}

static inline void bit_clear(uint64_t page) {
    bitmap[page / 8] &= (uint8_t)~(1u << (page % 8));
}

static inline bool bit_test(uint64_t page) {
    return (bitmap[page / 8] >> (page % 8)) & 1;
}

void pmm_init(struct limine_memmap_response *memmap, uint64_t hhdm) {
    hhdm_offset = hhdm;

    uint64_t highest = 0;
    for (uint64_t i = 0; i < memmap->entry_count; i++) {
        struct limine_memmap_entry *e = memmap->entries[i];
        if (e->type == LIMINE_MEMMAP_USABLE) {
            uint64_t top = e->base + e->length;
            if (top > highest) {
                highest = top;
            }
        }
    }

    bitmap_pages = highest / PAGE_SIZE;
    uint64_t bitmap_bytes = (bitmap_pages + 7) / 8;
    uint64_t bitmap_size = (bitmap_bytes + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);

    /* Colocar el mapa de bits en la primera zona libre donde quepa. */
    uint64_t bitmap_phys = 0;
    for (uint64_t i = 0; i < memmap->entry_count; i++) {
        struct limine_memmap_entry *e = memmap->entries[i];
        if (e->type == LIMINE_MEMMAP_USABLE && e->base >= LOW_MEMORY_LIMIT
         && e->length >= bitmap_size) {
            bitmap_phys = e->base;
            break;
        }
    }
    if (bitmap_phys == 0) {
        kpanic("no hay memoria para el mapa de paginas fisicas");
    }

    bitmap = phys_to_virt(bitmap_phys);
    memset(bitmap, 0xff, bitmap_size);

    for (uint64_t i = 0; i < memmap->entry_count; i++) {
        struct limine_memmap_entry *e = memmap->entries[i];
        if (e->type != LIMINE_MEMMAP_USABLE) {
            continue;
        }
        for (uint64_t p = e->base; p + PAGE_SIZE <= e->base + e->length; p += PAGE_SIZE) {
            total_usable++;
            if (p < LOW_MEMORY_LIMIT) {
                continue;
            }
            if (p >= bitmap_phys && p < bitmap_phys + bitmap_size) {
                continue;
            }
            bit_clear(p / PAGE_SIZE);
            free_count++;
        }
    }
}

/* Protege el mapa de páginas: un cambio de hilo (o, más adelante, otro
 * procesador) a mitad de pedir o devolver una página la daría dos veces. */
static struct spinlock pmm_lock;

uint64_t pmm_alloc_page(void) {
    uint64_t flags = spin_lock(&pmm_lock);
    for (uint64_t n = 0; n < bitmap_pages; n++) {
        uint64_t page = (search_hint + n) % bitmap_pages;
        if (!bit_test(page)) {
            bit_set(page);
            free_count--;
            search_hint = page + 1;
            spin_unlock(&pmm_lock, flags);
            uint64_t phys = page * PAGE_SIZE;
            memset(phys_to_virt(phys), 0, PAGE_SIZE); /* Nada de lo que tenía otro programa. */
            return phys;
        }
    }
    spin_unlock(&pmm_lock, flags);
    return 0;
}

uint64_t pmm_alloc_contiguous(uint64_t count, uint64_t limit) {
    uint64_t last = limit / PAGE_SIZE < bitmap_pages ? limit / PAGE_SIZE : bitmap_pages;
    uint64_t flags = spin_lock(&pmm_lock);
    uint64_t run = 0;
    for (uint64_t page = 1; page < last; page++) {
        run = bit_test(page) ? 0 : run + 1;
        if (run == count) {
            uint64_t first = page + 1 - count;
            for (uint64_t i = first; i <= page; i++) bit_set(i);
            free_count -= count;
            spin_unlock(&pmm_lock, flags);
            memset(phys_to_virt(first * PAGE_SIZE), 0, count * PAGE_SIZE);
            return first * PAGE_SIZE;
        }
    }
    spin_unlock(&pmm_lock, flags);
    return 0;
}

void pmm_free_page(uint64_t phys) {
    uint64_t page = phys / PAGE_SIZE;
    uint64_t flags = spin_lock(&pmm_lock);
    if (phys % PAGE_SIZE != 0 || page >= bitmap_pages || !bit_test(page)) {
        spin_unlock(&pmm_lock, flags);
        kpanic("liberacion de pagina fisica invalida: %lx", phys);
    }
    bit_clear(page);
    free_count++;
    spin_unlock(&pmm_lock, flags);
}

uint64_t pmm_total_pages(void) {
    return total_usable;
}

uint64_t pmm_free_pages(void) {
    return free_count;
}
