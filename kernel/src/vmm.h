/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Memoria virtual: tablas de páginas propias de MONE (paginación de 4 niveles). */
#ifndef MONE_VMM_H
#define MONE_VMM_H

#include <stdint.h>

struct limine_memmap_response;

#define VMM_WRITE    (1ULL << 1)
#define VMM_USER     (1ULL << 2)
#define VMM_NO_EXEC  (1ULL << 63)

/* Tipos de caché, según la tabla PAT que deja Limine. */
enum vmm_cache {
    VMM_CACHE_WRITE_BACK,     /* Memoria normal. */
    VMM_CACHE_WRITE_COMBINE,  /* Pantalla. */
    VMM_CACHE_UNCACHED,       /* Registros de dispositivos. */
};

/* Crea las tablas del kernel y pasa a usarlas. */
void vmm_init(struct limine_memmap_response *memmap,
              uint64_t kernel_phys, uint64_t kernel_virt,
              uint64_t fb_virt, uint64_t fb_size);

/* Asocia una página virtual a una física en las tablas del kernel. */
void vmm_map_page(uint64_t virt, uint64_t phys, uint64_t flags, enum vmm_cache cache);
void vmm_unmap_page(uint64_t virt);

/* Asegura que [phys, phys+size) se ve en el mapa directo con la caché indicada.
 * Devuelve la dirección virtual. Sirve para tablas ACPI y registros de dispositivos. */
void *vmm_map_physical(uint64_t phys, uint64_t size, enum vmm_cache cache);

/* Traduce una dirección virtual a física, o 0 si no está asociada. */
uint64_t vmm_translate(uint64_t virt);

/* Espacios de memoria: cada proceso tiene su propia tabla principal. La mitad
 * superior (el kernel) es común a todos; la inferior es del proceso. */
uint64_t vmm_kernel_space(void);
uint64_t vmm_create_space(void);
void vmm_switch_space(uint64_t space);
void vmm_map_in(uint64_t space, uint64_t virt, uint64_t phys, uint64_t flags);
/* Dirección física asociada a virt en ese espacio (0 si no hay), y sus bits. */
uint64_t vmm_lookup_in(uint64_t space, uint64_t virt, uint64_t *flags_out);
/* Libera la mitad inferior del espacio (páginas y tablas) y la tabla principal. */
void vmm_destroy_space(uint64_t space);

/* Para la memoria virtual de los programas de Windows. Una página puede estar
 * "aparcada": sigue siendo del proceso pero sin acceso (PAGE_NOACCESS). */
#include <stdbool.h>
/* Página física en virt (accesible o aparcada), o 0. */
uint64_t vmm_page_in(uint64_t space, uint64_t virt);
/* ¿La página es común a varios procesos (no se libera con el espacio)? */
bool vmm_page_shared(uint64_t space, uint64_t virt);
/* Asocia (o cambia los permisos de) una página. shared: no se libera con el espacio. */
void vmm_set_page(uint64_t space, uint64_t virt, uint64_t phys, uint64_t flags, bool access, bool shared);
/* Quita la página y devuelve su dirección física (0 si no había). */
uint64_t vmm_take_page(uint64_t space, uint64_t virt, bool *shared);

#endif
