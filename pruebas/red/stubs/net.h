/* Lo mínimo de net.h para probar los controladores en Linux. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define NET_FRAME_MAX 1518
struct netif;
struct netif_ops {
    bool (*send)(struct netif *nif, const void *frame, size_t len);
    size_t (*poll)(struct netif *nif, void *buf);
    bool (*link_up)(struct netif *nif);
};
struct netif {
    char name[8];
    bool link;
    const struct netif_ops *ops;
    void *driver;
    uint64_t rx_dropped;
};
struct netif *net_register(const struct netif_ops *ops, void *driver, const char *model, const uint8_t mac[6]);
