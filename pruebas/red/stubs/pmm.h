/* En la prueba, "física" = dirección normal de la memoria del programa. */
#include <stdint.h>
#define PAGE_SIZE 4096
static inline void *phys_to_virt(uint64_t phys) { return (void *)(uintptr_t)phys; }
uint64_t pmm_alloc_contiguous(uint64_t count, uint64_t limit);
