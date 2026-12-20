/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Controlador de las tarjetas de red Intel PRO/1000 ("e1000"): la 82540EM
 * que emulan QEMU, VirtualBox y VMware, sus hermanas de PC de escritorio y
 * servidor, y la 82574L/82583V ("e1000e", la que QEMU pone en las PC q35).
 *
 * Se usan los descriptores "clásicos", que entienden todas: un anillo de 32
 * para recibir y otro de 32 para mandar, con un búfer de 2 KiB cada uno.
 * Se revisa el anillo de recepción desde el hilo de la red (sin
 * interrupciones por ahora). La tarjeta solo puede escribir en esos búferes:
 * cada trama se copia y se mide antes de dársela a la pila de red. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "e1000.h"
#include "heap.h"
#include "net.h"
#include "pci.h"
#include "pmm.h"
#include "random.h"
#include "timer.h"
#include "vmm.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

/* Registros. */
#define REG_CTRL   0x0000
#define REG_STATUS 0x0008
#define REG_EERD   0x0014
#define REG_ICR    0x00c0
#define REG_IMC    0x00d8
#define REG_RCTL   0x0100
#define REG_TCTL   0x0400
#define REG_TIPG   0x0410
#define REG_RDBAL  0x2800
#define REG_RDBAH  0x2804
#define REG_RDLEN  0x2808
#define REG_RDH    0x2810
#define REG_RDT    0x2818
#define REG_RDTR   0x2820
#define REG_TDBAL  0x3800
#define REG_TDBAH  0x3804
#define REG_TDLEN  0x3808
#define REG_TDH    0x3810
#define REG_TDT    0x3818
#define REG_TXDCTL 0x3828
#define REG_MTA    0x5200
#define REG_RAL    0x5400
#define REG_RAH    0x5404
#define REG_GCR    0x5b00

#define CTRL_LRST    (1u << 3)
#define CTRL_ASDE    (1u << 5)
#define CTRL_SLU     (1u << 6)
#define CTRL_ILOS    (1u << 7)
#define CTRL_RST     (1u << 26)
#define CTRL_VME     (1u << 30)
#define CTRL_PHY_RST (1u << 31)
#define STATUS_LU    (1u << 1)

#define RCTL_EN    (1u << 1)
#define RCTL_BAM   (1u << 15)  /* Aceptar difusión (ARP, DHCP). */
#define RCTL_SECRC (1u << 26)  /* Quitar el CRC de Ethernet. */
#define TCTL_EN    (1u << 1)
#define TCTL_PSP   (1u << 3)

#define TX_CMD_EOP  (1u << 0)
#define TX_CMD_IFCS (1u << 1)
#define TX_CMD_RS   (1u << 3)
#define DESC_DD     (1u << 0)
#define RX_EOP      (1u << 1)

#define RING   32
#define BUF_SZ 2048

struct rx_desc {
    uint64_t addr;
    uint16_t length;
    uint16_t checksum;
    uint8_t status;
    uint8_t errors;
    uint16_t special;
} __attribute__((packed));

struct tx_desc {
    uint64_t addr;
    uint16_t length;
    uint8_t cso;
    uint8_t cmd;
    uint8_t status;
    uint8_t css;
    uint16_t special;
} __attribute__((packed));

struct e1000 {
    volatile uint8_t *regs;
    volatile struct rx_desc *rx;
    volatile struct tx_desc *tx;
    uint8_t *rx_buf[RING];
    uint8_t *tx_buf[RING];
    uint32_t rx_cur, tx_cur;
};

static const struct {
    uint16_t id;
    bool e1000e;
    const char *model;
} models[] = {
    { 0x100e, false, "Intel 82540EM (e1000)" },
    { 0x100f, false, "Intel 82545EM (e1000)" },
    { 0x1004, false, "Intel 82543GC (e1000)" },
    { 0x1010, false, "Intel 82546EB (e1000)" },
    { 0x1026, false, "Intel 82545GM (e1000)" },
    { 0x1076, false, "Intel 82541GI (e1000)" },
    { 0x107c, false, "Intel 82541PI (e1000)" },
    { 0x10d3, true,  "Intel 82574L (e1000e)" },
    { 0x10f6, true,  "Intel 82574LA (e1000e)" },
    { 0x150c, true,  "Intel 82583V (e1000e)" },
};

static inline uint32_t rd(struct e1000 *e, uint32_t reg) {
    return *(volatile uint32_t *)(e->regs + reg);
}

static inline void wr(struct e1000 *e, uint32_t reg, uint32_t v) {
    *(volatile uint32_t *)(e->regs + reg) = v;
}

static bool e1000_send(struct netif *nif, const void *frame, size_t len) {
    struct e1000 *e = nif->driver;
    if (len > BUF_SZ) {
        return false;
    }
    volatile struct tx_desc *d = &e->tx[e->tx_cur];
    if (!(d->status & DESC_DD)) {
        return false;   /* La tarjeta todavía no mandó lo que había aquí. */
    }
    memcpy(e->tx_buf[e->tx_cur], frame, len);
    d->length = (uint16_t)len;
    d->cso = 0;
    d->cmd = TX_CMD_EOP | TX_CMD_IFCS | TX_CMD_RS;
    d->status = 0;
    __asm__ volatile ("" : : : "memory");
    e->tx_cur = (e->tx_cur + 1) % RING;
    wr(e, REG_TDT, e->tx_cur);
    return true;
}

static size_t e1000_poll(struct netif *nif, void *buf) {
    struct e1000 *e = nif->driver;
    for (int tries = 0; tries < RING; tries++) {
        volatile struct rx_desc *d = &e->rx[e->rx_cur];
        if (!(d->status & DESC_DD)) {
            return 0;
        }
        __asm__ volatile ("" : : : "memory");
        size_t len = d->length;
        bool good = (d->status & RX_EOP) && d->errors == 0 && len >= 14 && len <= NET_FRAME_MAX;
        if (good) {
            memcpy(buf, e->rx_buf[e->rx_cur], len);
        } else {
            nif->rx_dropped++;  /* Trama partida, con errores o demasiado grande. */
        }
        d->status = 0;
        uint32_t done = e->rx_cur;
        e->rx_cur = (e->rx_cur + 1) % RING;
        wr(e, REG_RDT, done);   /* Devuelve el descriptor a la tarjeta. */
        if (good) {
            return len;
        }
    }
    return 0;
}

static bool e1000_link_up(struct netif *nif) {
    struct e1000 *e = nif->driver;
    return (rd(e, REG_STATUS) & STATUS_LU) != 0;
}

static const struct netif_ops e1000_ops = {
    .send = e1000_send,
    .poll = e1000_poll,
    .link_up = e1000_link_up,
};

/* Dos búferes de 2 KiB por página. */
static bool alloc_buffers(uint8_t **bufs, uint64_t *phys) {
    for (int i = 0; i < RING; i += 2) {
        uint64_t p = pmm_alloc_page();
        if (p == 0) {
            return false;
        }
        for (int j = 0; j < 2; j++) {
            bufs[i + j] = (uint8_t *)phys_to_virt(p) + j * BUF_SZ;
            phys[i + j] = p + (uint64_t)j * BUF_SZ;
        }
    }
    return true;
}

static void read_mac(struct e1000 *e, uint8_t mac[6]) {
    uint32_t lo = rd(e, REG_RAL);
    uint32_t hi = rd(e, REG_RAH);
    for (int i = 0; i < 4; i++) mac[i] = (uint8_t)(lo >> (i * 8));
    mac[4] = (uint8_t)hi;
    mac[5] = (uint8_t)(hi >> 8);
    bool zero = (lo | (hi & 0xffff)) == 0;
    if (zero || (mac[0] & 1)) {
        /* La tarjeta no trajo una dirección válida: se inventa una
         * "administrada localmente" (bit 1 del primer byte). */
        random_bytes(mac, 6);
        mac[0] = (uint8_t)((mac[0] & 0xfc) | 0x02);
        wr(e, REG_RAL, (uint32_t)mac[0] | ((uint32_t)mac[1] << 8) | ((uint32_t)mac[2] << 16) | ((uint32_t)mac[3] << 24));
        wr(e, REG_RAH, (uint32_t)mac[4] | ((uint32_t)mac[5] << 8) | (1u << 31));
    }
}

static bool setup(struct pci_device *pci, const char *model, bool e1000e) {
    if (pci->bar_is_io[0] || pci->bar[0] == 0) {
        return false;
    }
    struct e1000 *e = kzalloc(sizeof(*e));
    if (e == NULL) {
        return false;
    }
    pci_enable_bus_master(pci);
    e->regs = vmm_map_physical(pci->bar[0], 0x20000, VMM_CACHE_UNCACHED);

    /* Reinicio completo de la tarjeta, con las interrupciones tapadas. */
    wr(e, REG_IMC, 0xffffffff);
    wr(e, REG_CTRL, rd(e, REG_CTRL) | CTRL_RST);
    timer_sleep_ms(20);
    for (int i = 0; i < 100 && (rd(e, REG_CTRL) & CTRL_RST); i++) {
        timer_sleep_ms(10);
    }
    wr(e, REG_IMC, 0xffffffff);
    (void)rd(e, REG_ICR);

    uint32_t ctrl = rd(e, REG_CTRL);
    ctrl |= CTRL_SLU | CTRL_ASDE;
    ctrl &= ~(CTRL_LRST | CTRL_ILOS | CTRL_VME | CTRL_PHY_RST);
    wr(e, REG_CTRL, ctrl);
    if (e1000e) {
        /* 82574: arreglo de una errata de Intel para que el DMA funcione. */
        wr(e, REG_GCR, rd(e, REG_GCR) | (1u << 22));
    }

    uint8_t mac[6];
    read_mac(e, mac);
    for (int i = 0; i < 128; i++) {
        wr(e, REG_MTA + (uint32_t)i * 4, 0);   /* Sin grupos de multidifusión. */
    }

    /* Anillos: cada uno cabe en una página (32 x 16 bytes). */
    uint64_t rx_ring = pmm_alloc_page();
    uint64_t tx_ring = pmm_alloc_page();
    uint64_t rx_phys[RING], tx_phys[RING];
    if (rx_ring == 0 || tx_ring == 0 || !alloc_buffers(e->rx_buf, rx_phys) || !alloc_buffers(e->tx_buf, tx_phys)) {
        return false;
    }
    e->rx = phys_to_virt(rx_ring);
    e->tx = phys_to_virt(tx_ring);
    for (int i = 0; i < RING; i++) {
        e->rx[i].addr = rx_phys[i];
        e->rx[i].status = 0;
        e->tx[i].addr = tx_phys[i];
        e->tx[i].status = DESC_DD;   /* Libre. */
        e->tx[i].cmd = 0;
    }

    wr(e, REG_RDBAL, (uint32_t)rx_ring);
    wr(e, REG_RDBAH, (uint32_t)(rx_ring >> 32));
    wr(e, REG_RDLEN, RING * sizeof(struct rx_desc));
    wr(e, REG_RDH, 0);
    wr(e, REG_RDT, RING - 1);
    wr(e, REG_RDTR, 0);
    e->rx_cur = 0;
    wr(e, REG_RCTL, RCTL_EN | RCTL_BAM | RCTL_SECRC);   /* Búferes de 2048 bytes. */

    wr(e, REG_TDBAL, (uint32_t)tx_ring);
    wr(e, REG_TDBAH, (uint32_t)(tx_ring >> 32));
    wr(e, REG_TDLEN, RING * sizeof(struct tx_desc));
    wr(e, REG_TDH, 0);
    wr(e, REG_TDT, 0);
    e->tx_cur = 0;
    if (e1000e) {
        /* Escribir cada descriptor terminado (como hace Linux en la 82574). */
        wr(e, REG_TXDCTL, (rd(e, REG_TXDCTL) & ~0x003f0000u) | 0x01010000u);
    }
    wr(e, REG_TCTL, TCTL_EN | TCTL_PSP | (0x0fu << 4) | (0x3fu << 12));
    wr(e, REG_TIPG, 10 | (8u << 10) | (6u << 20));

    return net_register(&e1000_ops, e, model, mac) != NULL;
}

int e1000_init(void) {
    int found = 0;
    for (int i = 0; i < pci_device_count(); i++) {
        struct pci_device *d = pci_get(i);
        if (d->vendor != 0x8086 || d->class_code != 0x02) {
            continue;
        }
        for (size_t m = 0; m < sizeof(models) / sizeof(models[0]); m++) {
            if (models[m].id == d->device) {
                if (setup(d, models[m].model, models[m].e1000e)) {
                    found++;
                }
                break;
            }
        }
    }
    return found;
}
