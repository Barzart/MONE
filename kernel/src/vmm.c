/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <limine.h>
#include "console.h"
#include "cpu.h"
#include "pmm.h"
#include "vmm.h"

#define PTE_PRESENT   (1ULL << 0)
#define PTE_WRITE     (1ULL << 1)
#define PTE_USER      (1ULL << 2)
#define PTE_PWT       (1ULL << 3)
#define PTE_PCD       (1ULL << 4)
#define PTE_HUGE      (1ULL << 7)  /* En tablas de nivel 2: página de 2 MiB. */
#define PTE_PAT_4K    (1ULL << 7)  /* En tablas de nivel 1: bit PAT. */
#define PTE_PAT_2M    (1ULL << 12)
#define PTE_ADDR_MASK 0x000ffffffffff000ULL
#define PTE_PARKED    (1ULL << 9)  /* Sin acceso, pero la página física sigue siendo del proceso. */
#define PTE_SHARED    (1ULL << 10) /* Página común a varios procesos: no se libera con el espacio. */

#define HUGE_PAGE_SIZE 0x200000ULL

extern char __kernel_start[], __requests_end[];
extern char __text_start[], __text_end[];
extern char __rodata_start[], __rodata_end[];
extern char __data_start[], __data_end[];

static uint64_t *pml4;
static uint64_t pml4_phys;

/* Bits de caché según la tabla PAT de Limine: WB = PAT0, WC = PAT5, UC = PAT3. */
static uint64_t cache_bits(enum vmm_cache cache, bool huge) {
    switch (cache) {
    case VMM_CACHE_WRITE_COMBINE:
        return (huge ? PTE_PAT_2M : PTE_PAT_4K) | PTE_PWT;
    case VMM_CACHE_UNCACHED:
        return PTE_PCD | PTE_PWT;
    case VMM_CACHE_WRITE_BACK:
    default:
        return 0;
    }
}

/* Devuelve la tabla del siguiente nivel, creándola si hace falta.
 * Devuelve NULL si la entrada es una página grande. */
static uint64_t *next_table(uint64_t *table, uint64_t index, bool create) {
    uint64_t entry = table[index];
    if (entry & PTE_PRESENT) {
        if (entry & PTE_HUGE) {
            return NULL;
        }
        return phys_to_virt(entry & PTE_ADDR_MASK);
    }
    if (!create) {
        return NULL;
    }
    uint64_t phys = pmm_alloc_page();
    if (phys == 0) {
        kpanic("sin memoria para tablas de paginas");
    }
    /* Los niveles intermedios son permisivos; las restricciones van en la hoja. */
    table[index] = phys | PTE_PRESENT | PTE_WRITE | PTE_USER;
    return phys_to_virt(phys);
}

static void map_4k(uint64_t *root, uint64_t virt, uint64_t phys, uint64_t flags, enum vmm_cache cache) {
    uint64_t *pdpt = next_table(root, (virt >> 39) & 0x1ff, true);
    uint64_t *pd = next_table(pdpt, (virt >> 30) & 0x1ff, true);
    uint64_t *pt = next_table(pd, (virt >> 21) & 0x1ff, true);
    if (pt == NULL) {
        /* Ya cubierta por una página de 2 MiB. */
        return;
    }
    pt[(virt >> 12) & 0x1ff] = (phys & PTE_ADDR_MASK) | PTE_PRESENT | flags | cache_bits(cache, false);
}

static void map_2m(uint64_t virt, uint64_t phys, uint64_t flags, enum vmm_cache cache) {
    uint64_t *pdpt = next_table(pml4, (virt >> 39) & 0x1ff, true);
    uint64_t *pd = next_table(pdpt, (virt >> 30) & 0x1ff, true);
    uint64_t index = (virt >> 21) & 0x1ff;
    if ((pd[index] & PTE_PRESENT) && !(pd[index] & PTE_HUGE)) {
        /* Ya hay una tabla de 4 KiB aquí: mapear página a página. */
        for (uint64_t off = 0; off < HUGE_PAGE_SIZE; off += PAGE_SIZE) {
            map_4k(pml4, virt + off, phys + off, flags, cache);
        }
        return;
    }
    pd[index] = (phys & PTE_ADDR_MASK) | PTE_PRESENT | PTE_HUGE | flags | cache_bits(cache, true);
}

/* Mapea un rango usando páginas de 2 MiB donde la alineación lo permite. */
static void map_range(uint64_t virt, uint64_t phys, uint64_t size, uint64_t flags, enum vmm_cache cache) {
    uint64_t end = phys + size;
    phys &= ~(PAGE_SIZE - 1);
    virt &= ~(PAGE_SIZE - 1);
    while (phys < end) {
        if ((phys % HUGE_PAGE_SIZE) == 0 && (virt % HUGE_PAGE_SIZE) == 0
         && end - phys >= HUGE_PAGE_SIZE) {
            map_2m(virt, phys, flags, cache);
            phys += HUGE_PAGE_SIZE;
            virt += HUGE_PAGE_SIZE;
        } else {
            map_4k(pml4, virt, phys, flags, cache);
            phys += PAGE_SIZE;
            virt += PAGE_SIZE;
        }
    }
}

static void map_kernel_section(char *start, char *end, uint64_t kernel_phys,
                               uint64_t kernel_virt, uint64_t flags) {
    uint64_t s = (uint64_t)start & ~(PAGE_SIZE - 1);
    uint64_t e = ((uint64_t)end + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    for (uint64_t v = s; v < e; v += PAGE_SIZE) {
        map_4k(pml4, v, v - kernel_virt + kernel_phys, flags, VMM_CACHE_WRITE_BACK);
    }
}

void vmm_init(struct limine_memmap_response *memmap,
              uint64_t kernel_phys, uint64_t kernel_virt,
              uint64_t fb_virt, uint64_t fb_size) {
    pml4_phys = pmm_alloc_page();
    if (pml4_phys == 0) {
        kpanic("sin memoria para la tabla de paginas principal");
    }
    pml4 = phys_to_virt(pml4_phys);

    /* Crear de antemano las 256 entradas de la mitad superior: así todos los
     * espacios de memoria de los procesos comparten la parte del kernel y
     * cualquier cambio en ella se ve en todos. */
    for (uint64_t i = 256; i < 512; i++) {
        next_table(pml4, i, true);
        pml4[i] &= ~PTE_USER;
    }

    /* Mapa directo de toda la memoria que el kernel puede necesitar leer. */
    for (uint64_t i = 0; i < memmap->entry_count; i++) {
        struct limine_memmap_entry *e = memmap->entries[i];
        switch (e->type) {
        case LIMINE_MEMMAP_USABLE:
        case LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE:
        case LIMINE_MEMMAP_EXECUTABLE_AND_MODULES:
        case LIMINE_MEMMAP_ACPI_RECLAIMABLE:
        case LIMINE_MEMMAP_ACPI_NVS:
            map_range(e->base + hhdm_offset, e->base, e->length,
                      VMM_WRITE | VMM_NO_EXEC, VMM_CACHE_WRITE_BACK);
            break;
        default:
            break;
        }
    }

    /* La pantalla, con caché de escritura combinada. */
    if (fb_virt != 0 && fb_size != 0) {
        map_range(fb_virt, fb_virt - hhdm_offset, fb_size,
                  VMM_WRITE | VMM_NO_EXEC, VMM_CACHE_WRITE_COMBINE);
    }

    /* El kernel, con permisos por sección: código ejecutable y de solo lectura,
     * datos de solo lectura, y datos escribibles no ejecutables. */
    map_kernel_section(__kernel_start, __requests_end, kernel_phys, kernel_virt, VMM_WRITE | VMM_NO_EXEC);
    map_kernel_section(__text_start, __text_end, kernel_phys, kernel_virt, 0);
    map_kernel_section(__rodata_start, __rodata_end, kernel_phys, kernel_virt, VMM_NO_EXEC);
    map_kernel_section(__data_start, __data_end, kernel_phys, kernel_virt, VMM_WRITE | VMM_NO_EXEC);

    write_cr3(pml4_phys);
}

void vmm_map_page(uint64_t virt, uint64_t phys, uint64_t flags, enum vmm_cache cache) {
    map_4k(pml4, virt, phys, flags, cache);
    invlpg(virt);
}

void vmm_unmap_page(uint64_t virt) {
    uint64_t *pdpt = next_table(pml4, (virt >> 39) & 0x1ff, false);
    if (pdpt == NULL) return;
    uint64_t *pd = next_table(pdpt, (virt >> 30) & 0x1ff, false);
    if (pd == NULL) return;
    uint64_t *pt = next_table(pd, (virt >> 21) & 0x1ff, false);
    if (pt == NULL) return;
    pt[(virt >> 12) & 0x1ff] = 0;
    invlpg(virt);
}

void *vmm_map_physical(uint64_t phys, uint64_t size, enum vmm_cache cache) {
    uint64_t start = phys & ~(PAGE_SIZE - 1);
    uint64_t end = (phys + size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    for (uint64_t p = start; p < end; p += PAGE_SIZE) {
        uint64_t v = p + hhdm_offset;
        if (vmm_translate(v) == 0) {
            vmm_map_page(v, p, VMM_WRITE | VMM_NO_EXEC, cache);
        }
    }
    return phys_to_virt(phys);
}

uint64_t vmm_translate(uint64_t virt) {
    uint64_t entry = pml4[(virt >> 39) & 0x1ff];
    if (!(entry & PTE_PRESENT)) return 0;
    uint64_t *pdpt = phys_to_virt(entry & PTE_ADDR_MASK);
    entry = pdpt[(virt >> 30) & 0x1ff];
    if (!(entry & PTE_PRESENT)) return 0;
    uint64_t *pd = phys_to_virt(entry & PTE_ADDR_MASK);
    entry = pd[(virt >> 21) & 0x1ff];
    if (!(entry & PTE_PRESENT)) return 0;
    if (entry & PTE_HUGE) {
        return (entry & PTE_ADDR_MASK & ~(HUGE_PAGE_SIZE - 1)) + (virt & (HUGE_PAGE_SIZE - 1));
    }
    uint64_t *pt = phys_to_virt(entry & PTE_ADDR_MASK);
    entry = pt[(virt >> 12) & 0x1ff];
    if (!(entry & PTE_PRESENT)) return 0;
    return (entry & PTE_ADDR_MASK) + (virt & (PAGE_SIZE - 1));
}

/* --- Espacios de memoria de los procesos --- */

uint64_t vmm_kernel_space(void) {
    return pml4_phys;
}

uint64_t vmm_create_space(void) {
    uint64_t phys = pmm_alloc_page();
    if (phys == 0) {
        return 0;
    }
    uint64_t *root = phys_to_virt(phys);
    for (int i = 256; i < 512; i++) {
        root[i] = pml4[i];
    }
    return phys;
}

void vmm_switch_space(uint64_t space) {
    if (read_cr3() != space) {
        write_cr3(space);
    }
}

void vmm_map_in(uint64_t space, uint64_t virt, uint64_t phys, uint64_t flags) {
    map_4k(phys_to_virt(space), virt, phys, flags, VMM_CACHE_WRITE_BACK);
}

uint64_t vmm_lookup_in(uint64_t space, uint64_t virt, uint64_t *flags_out) {
    uint64_t *table = phys_to_virt(space);
    int shifts[3] = { 39, 30, 21 };
    for (int level = 0; level < 3; level++) {
        uint64_t entry = table[(virt >> shifts[level]) & 0x1ff];
        if (!(entry & PTE_PRESENT) || (entry & PTE_HUGE)) {
            return 0;
        }
        table = phys_to_virt(entry & PTE_ADDR_MASK);
    }
    uint64_t entry = table[(virt >> 12) & 0x1ff];
    if (!(entry & PTE_PRESENT)) {
        return 0;
    }
    if (flags_out != NULL) {
        *flags_out = entry & ~PTE_ADDR_MASK;
    }
    return (entry & PTE_ADDR_MASK) + (virt & (PAGE_SIZE - 1));
}

void vmm_destroy_space(uint64_t space) {
    uint64_t *root = phys_to_virt(space);
    /* Solo la mitad inferior pertenece al proceso. */
    for (int i = 0; i < 256; i++) {
        if (!(root[i] & PTE_PRESENT)) continue;
        uint64_t *pdpt = phys_to_virt(root[i] & PTE_ADDR_MASK);
        for (int j = 0; j < 512; j++) {
            if (!(pdpt[j] & PTE_PRESENT)) continue;
            uint64_t *pd = phys_to_virt(pdpt[j] & PTE_ADDR_MASK);
            for (int k = 0; k < 512; k++) {
                if (!(pd[k] & PTE_PRESENT)) continue;
                uint64_t *pt = phys_to_virt(pd[k] & PTE_ADDR_MASK);
                for (int l = 0; l < 512; l++) {
                    if ((pt[l] & (PTE_PRESENT | PTE_PARKED)) && !(pt[l] & PTE_SHARED)) {
                        pmm_free_page(pt[l] & PTE_ADDR_MASK);
                    }
                }
                pmm_free_page(pd[k] & PTE_ADDR_MASK);
            }
            pmm_free_page(pdpt[j] & PTE_ADDR_MASK);
        }
        pmm_free_page(root[i] & PTE_ADDR_MASK);
    }
    pmm_free_page(space);
}

/* --- Páginas de un proceso, una por una (memoria virtual de Windows) --- */

static uint64_t *pte_in(uint64_t space, uint64_t virt, bool create) {
    uint64_t *root = phys_to_virt(space);
    uint64_t *pdpt = next_table(root, (virt >> 39) & 0x1ff, create);
    if (pdpt == NULL) return NULL;
    uint64_t *pd = next_table(pdpt, (virt >> 30) & 0x1ff, create);
    if (pd == NULL) return NULL;
    uint64_t *pt = next_table(pd, (virt >> 21) & 0x1ff, create);
    if (pt == NULL) return NULL;
    return &pt[(virt >> 12) & 0x1ff];
}

static void flush_if_current(uint64_t space, uint64_t virt) {
    if (read_cr3() == space) invlpg(virt);
}

uint64_t vmm_page_in(uint64_t space, uint64_t virt) {
    uint64_t *pte = pte_in(space, virt, false);
    if (pte == NULL || !(*pte & (PTE_PRESENT | PTE_PARKED))) return 0;
    return *pte & PTE_ADDR_MASK;
}

bool vmm_page_shared(uint64_t space, uint64_t virt) {
    uint64_t *pte = pte_in(space, virt, false);
    return pte != NULL && (*pte & (PTE_PRESENT | PTE_PARKED)) && (*pte & PTE_SHARED);
}

void vmm_set_page(uint64_t space, uint64_t virt, uint64_t phys, uint64_t flags, bool access, bool shared) {
    uint64_t *pte = pte_in(space, virt, true);
    uint64_t v = (phys & PTE_ADDR_MASK) | (shared ? PTE_SHARED : 0);
    if (access) {
        v |= PTE_PRESENT | (flags & (VMM_WRITE | VMM_USER | VMM_NO_EXEC));
    } else {
        v |= PTE_PARKED;
    }
    *pte = v;
    flush_if_current(space, virt);
}

uint64_t vmm_take_page(uint64_t space, uint64_t virt, bool *shared) {
    uint64_t *pte = pte_in(space, virt, false);
    if (pte == NULL || !(*pte & (PTE_PRESENT | PTE_PARKED))) return 0;
    uint64_t phys = *pte & PTE_ADDR_MASK;
    if (shared != NULL) *shared = (*pte & PTE_SHARED) != 0;
    *pte = 0;
    flush_if_current(space, virt);
    return phys;
}
