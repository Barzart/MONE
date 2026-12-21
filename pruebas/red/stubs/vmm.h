#include <stdint.h>
enum vmm_cache { VMM_CACHE_UNCACHED };
void *vmm_map_physical(uint64_t phys, uint64_t size, enum vmm_cache cache);
