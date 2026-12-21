/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Tarjeta de red virtio (virtio-net, especificación 1.x "moderna"): la que
 * usan QEMU/KVM, Proxmox y muchas nubes por ser la más rápida. MONE habla
 * con ella por las estructuras de configuración que la tarjeta anuncia en
 * sus "capacidades" PCI.
 *
 * Dos colas: la 0 recibe y la 1 manda, de 64 descriptores con un búfer de
 * 2 KiB cada uno. Cada trama va precedida de una cabecera virtio de 12
 * bytes (en cero al mandar: sin ayudas de suma de control ni TSO). Como el
 * e1000, se revisa desde el hilo de la red; lo que escribe la tarjeta se
 * mide antes de copiarlo. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "net.h"
#include "netdrv.h"
#include "heap.h"
#include "pci.h"
#include "pmm.h"
#include "timer.h"
#include "vmm.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

#define VIRTIO_VENDOR      0x1af4
#define CAP_VENDOR         0x09
#define CFG_COMMON         1
#define CFG_NOTIFY         2
#define CFG_DEVICE         4

#define ST_ACK        1
#define ST_DRIVER     2
#define ST_DRIVER_OK  4
#define ST_FEATURES_OK 8
#define ST_FAILED     128

#define F_MAC         (1ull << 5)
#define F_VERSION_1   (1ull << 32)

#define DESC_WRITE    2

#define QSIZE   64
#define BUF_SZ  2048
#define HDR     12   /* virtio_net_hdr con num_buffers (VERSION_1). */

/* Registros comunes (struct virtio_pci_common_cfg). */
#define C_DFSELECT  0x00
#define C_DF        0x04
#define C_GFSELECT  0x08
#define C_GF        0x0c
#define C_STATUS    0x14
#define C_QSELECT   0x16
#define C_QSIZE     0x18
#define C_QENABLE   0x1c
#define C_QNOTIFY   0x1e
#define C_QDESC     0x20
#define C_QDRIVER   0x28
#define C_QDEVICE   0x30

struct vq_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} __attribute__((packed));

struct vq {
    uint16_t size;
    volatile struct vq_desc *desc;
    volatile uint16_t *avail;   /* flags, idx, ring[size] */
    volatile uint16_t *used;    /* flags, idx, luego {id u32, len u32}[size] */
    uint16_t last_used;
    volatile uint16_t *notify;
    uint8_t *buf[QSIZE];
    uint16_t in_flight;         /* Solo la cola de envío. */
    uint16_t next;              /* Siguiente descriptor libre (envío). */
};

struct vnet {
    volatile uint8_t *common;
    volatile uint8_t *device;
    struct vq rx, tx;
};

static inline void barrier(void) {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

static uint8_t cfg8(struct pci_device *d, uint8_t off) {
    return (uint8_t)(pci_read32(d->bus, d->slot, d->function, off & 0xfc) >> ((off & 3) * 8));
}

static uint32_t cfg32(struct pci_device *d, uint8_t off) {
    return pci_read32(d->bus, d->slot, d->function, off);
}

/* Dirección (ya en el mapa del kernel) de la estructura de tipo type. */
static volatile uint8_t *find_cfg(struct pci_device *d, uint8_t type, uint32_t *extra) {
    if (!(cfg32(d, 0x04) & (1u << 20))) return NULL;   /* Sin lista de capacidades. */
    uint8_t ptr = cfg8(d, 0x34) & 0xfc;
    for (int guard = 0; ptr != 0 && guard < 48; guard++) {
        if (cfg8(d, ptr) == CAP_VENDOR && cfg8(d, (uint8_t)(ptr + 3)) == type) {
            uint8_t bar = cfg8(d, (uint8_t)(ptr + 4));
            uint32_t offset = cfg32(d, (uint8_t)(ptr + 8));
            uint32_t length = cfg32(d, (uint8_t)(ptr + 12));
            if (bar > 5 || d->bar_is_io[bar] || d->bar[bar] == 0 || length == 0 || length > 0x100000) return NULL;
            if (extra != NULL) *extra = cfg32(d, (uint8_t)(ptr + 16));   /* notify_off_multiplier */
            return vmm_map_physical(d->bar[bar] + offset, length, VMM_CACHE_UNCACHED);
        }
        ptr = cfg8(d, (uint8_t)(ptr + 1)) & 0xfc;
    }
    return NULL;
}

#define R8(v, o)   (*(volatile uint8_t *)((v)->common + (o)))
#define R16(v, o)  (*(volatile uint16_t *)((v)->common + (o)))
#define R32(v, o)  (*(volatile uint32_t *)((v)->common + (o)))

static void w64(struct vnet *v, uint32_t off, uint64_t val) {
    R32(v, off) = (uint32_t)val;
    R32(v, off + 4) = (uint32_t)(val >> 32);
}

static bool setup_queue(struct vnet *v, struct vq *q, uint16_t index, volatile uint8_t *notify_base,
                        uint32_t multiplier, bool receive) {
    R16(v, C_QSELECT) = index;
    uint16_t max = R16(v, C_QSIZE);
    if (max == 0) return false;
    q->size = max < QSIZE ? max : QSIZE;
    if (q->size & (q->size - 1)) return false;   /* Debe ser potencia de 2. */
    R16(v, C_QSIZE) = q->size;
    uint64_t desc = pmm_alloc_page(), avail = pmm_alloc_page(), used = pmm_alloc_page();
    if (!desc || !avail || !used) return false;
    q->desc = phys_to_virt(desc);
    q->avail = phys_to_virt(avail);
    q->used = phys_to_virt(used);
    for (uint16_t i = 0; i < q->size; i += 2) {
        uint64_t page = pmm_alloc_page();
        if (!page) return false;
        for (int j = 0; j < 2; j++) {
            q->buf[i + j] = (uint8_t *)phys_to_virt(page) + j * BUF_SZ;
            q->desc[i + j].addr = page + (uint64_t)j * BUF_SZ;
            q->desc[i + j].len = BUF_SZ;
            q->desc[i + j].flags = receive ? DESC_WRITE : 0;
            q->desc[i + j].next = 0;
        }
    }
    w64(v, C_QDESC, desc);
    w64(v, C_QDRIVER, avail);
    w64(v, C_QDEVICE, used);
    q->notify = (volatile uint16_t *)(notify_base + (uint32_t)R16(v, C_QNOTIFY) * multiplier);
    if (receive) {
        /* Todos los búferes quedan a disposición de la tarjeta. */
        for (uint16_t i = 0; i < q->size; i++) q->avail[2 + i] = i;
        barrier();
        q->avail[1] = q->size;
    }
    R16(v, C_QENABLE) = 1;
    return true;
}

static bool vnet_send(struct netif *nif, const void *frame, size_t len) {
    struct vnet *v = nif->driver;
    struct vq *q = &v->tx;
    if (len + HDR > BUF_SZ) return false;
    /* Recuperar los descriptores que la tarjeta ya mandó. */
    while (q->last_used != q->used[1]) {
        q->last_used++;
        q->in_flight--;
    }
    if (q->in_flight >= q->size) return false;
    uint16_t i = q->next;
    q->next = (uint16_t)((q->next + 1) % q->size);
    memset(q->buf[i], 0, HDR);
    memcpy(q->buf[i] + HDR, frame, len);
    q->desc[i].len = (uint32_t)(len + HDR);
    q->desc[i].flags = 0;
    uint16_t idx = q->avail[1];
    q->avail[2 + idx % q->size] = i;
    barrier();
    q->avail[1] = (uint16_t)(idx + 1);
    q->in_flight++;
    barrier();
    *q->notify = 1;
    return true;
}

static size_t vnet_poll(struct netif *nif, void *buf) {
    struct vnet *v = nif->driver;
    struct vq *q = &v->rx;
    for (int tries = 0; tries < QSIZE; tries++) {
        if (q->last_used == q->used[1]) return 0;
        barrier();
        volatile uint32_t *elem = (volatile uint32_t *)(q->used + 2) + 2 * (q->last_used % q->size);
        uint32_t id = elem[0], len = elem[1];
        q->last_used++;
        if (id >= q->size) {
            nif->rx_dropped++;   /* La tarjeta devolvió un descriptor que no existe. */
            continue;
        }
        size_t flen = len > HDR ? len - HDR : 0;
        bool good = len <= BUF_SZ && flen >= 14 && flen <= NET_FRAME_MAX;
        if (good) {
            memcpy(buf, q->buf[id] + HDR, flen);
        } else {
            nif->rx_dropped++;
        }
        /* Devolver el búfer a la tarjeta. */
        q->desc[id].len = BUF_SZ;
        q->desc[id].flags = DESC_WRITE;
        uint16_t idx = q->avail[1];
        q->avail[2 + idx % q->size] = (uint16_t)id;
        barrier();
        q->avail[1] = (uint16_t)(idx + 1);
        barrier();
        *q->notify = 0;
        if (good) return flen;
    }
    return 0;
}

static bool vnet_link_up(struct netif *nif) {
    (void)nif;
    return true;   /* Sin VIRTIO_NET_F_STATUS: el cable virtual siempre está. */
}

static const struct netif_ops vnet_ops = {
    .send = vnet_send,
    .poll = vnet_poll,
    .link_up = vnet_link_up,
};

static bool setup(struct pci_device *d) {
    struct vnet *v = kzalloc(sizeof(*v));
    if (v == NULL) return false;
    pci_enable_bus_master(d);
    uint32_t multiplier = 0;
    v->common = find_cfg(d, CFG_COMMON, NULL);
    volatile uint8_t *notify = find_cfg(d, CFG_NOTIFY, &multiplier);
    v->device = find_cfg(d, CFG_DEVICE, NULL);
    if (v->common == NULL || notify == NULL) {
        kfree(v);
        return false;   /* Una virtio solo "antigua": no la usamos. */
    }
    R8(v, C_STATUS) = 0;   /* Reinicio. */
    for (int i = 0; i < 100 && R8(v, C_STATUS) != 0; i++) timer_sleep_ms(1);
    R8(v, C_STATUS) = ST_ACK;
    R8(v, C_STATUS) = ST_ACK | ST_DRIVER;

    R32(v, C_DFSELECT) = 0;
    uint64_t offered = R32(v, C_DF);
    R32(v, C_DFSELECT) = 1;
    offered |= (uint64_t)R32(v, C_DF) << 32;
    uint64_t wanted = offered & (F_MAC | F_VERSION_1);
    if (!(wanted & F_VERSION_1)) {
        R8(v, C_STATUS) = ST_FAILED;
        return false;
    }
    R32(v, C_GFSELECT) = 0;
    R32(v, C_GF) = (uint32_t)wanted;
    R32(v, C_GFSELECT) = 1;
    R32(v, C_GF) = (uint32_t)(wanted >> 32);
    R8(v, C_STATUS) = ST_ACK | ST_DRIVER | ST_FEATURES_OK;
    if (!(R8(v, C_STATUS) & ST_FEATURES_OK)) {
        R8(v, C_STATUS) = ST_FAILED;
        return false;
    }
    if (!setup_queue(v, &v->rx, 0, notify, multiplier, true)
     || !setup_queue(v, &v->tx, 1, notify, multiplier, false)) {
        R8(v, C_STATUS) = ST_FAILED;
        return false;
    }
    uint8_t mac[6];
    if ((wanted & F_MAC) && v->device != NULL) {
        for (int i = 0; i < 6; i++) mac[i] = v->device[i];
    } else {
        netdrv_random_mac(mac);
    }
    R8(v, C_STATUS) = ST_ACK | ST_DRIVER | ST_FEATURES_OK | ST_DRIVER_OK;
    /* Avisar que hay búferes de recepción. */
    *v->rx.notify = 0;
    return net_register(&vnet_ops, v, "virtio-net", mac) != NULL;
}

int virtio_net_init(void) {
    int found = 0;
    for (int i = 0; i < pci_device_count(); i++) {
        struct pci_device *d = pci_get(i);
        /* 0x1000: virtio-net transicional; 0x1041: solo moderna. */
        if (d->vendor == VIRTIO_VENDOR && (d->device == 0x1000 || d->device == 0x1041) && setup(d)) {
            found++;
        }
    }
    return found;
}
