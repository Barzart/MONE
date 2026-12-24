#include <stdint.h>
struct spinlock { int taken; };
static inline uint64_t spin_lock(struct spinlock *l) { l->taken = 1; return 0; }
static inline void spin_unlock(struct spinlock *l, uint64_t f) { (void)f; l->taken = 0; }
