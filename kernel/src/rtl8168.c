/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Tarjetas de red Realtek RTL8111/8168 (gigabit, PCI Express), RTL8169
 * (gigabit, PCI) y RTL8101/8102 (100 Mbit, PCI Express): la tarjeta con
 * cable más común en las placas base de los últimos 15 años.
 *
 * Funciona por memoria (MMIO) con dos anillos de descriptores de 16 bytes,
 * uno para recibir y otro para mandar; cada descriptor apunta a un búfer de
 * 2 KiB fijo. Sin interrupciones: el hilo de la red revisa los anillos.
 *
 * Lo que manda la tarjeta se revisa antes de usarlo: el largo de cada trama
 * (nunca más que su búfer ni que una trama Ethernet), que venga entera en
 * un solo búfer y sin errores. Las tramas cortas se rellenan con ceros al
 * mandarlas (así no salen restos de tramas anteriores).
 *
 * Linux tiene ajustes especiales para cada versión del chip (fallos de
 * fábrica, firmware para el PHY en las más nuevas); aquí solo va la puesta
 * en marcha común, que sirve en la mayoría. QEMU no emula esta tarjeta: la
 * lógica de los anillos se prueba en Linux con pruebas/red (make prueba-red)
 * y el resto hay que probarlo en una PC de verdad. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "console.h"
#include "heap.h"
#include "net.h"
#include "netdrv.h"
#include "pci.h"
#include "pmm.h"
#include "timer.h"
#include "vmm.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

/* Registros. */
#define R_MAC0      0x00
#define R_MAR0      0x08
#define R_TXDESC_LO 0x20
#define R_TXDESC_HI 0x24
#define R_CMD       0x37
#define R_TXPOLL    0x38
#define R_IMR       0x3c
#define R_ISR       0x3e
#define R_TXCFG     0x40
#define R_RXCFG     0x44
#define R_9346      0x50
#define R_PHYSTATUS 0x6c
#define R_RXMAXSIZE 0xda
#define R_CPCMD     0xe0
#define R_RXDESC_LO 0xe4
#define R_RXDESC_HI 0xe8
#define R_MAXTXPKT  0xec

#define CMD_RESET   0x10
#define CMD_RX      0x08
#define CMD_TX      0x04
#define TXPOLL_NPQ  0x40
#define UNLOCK_9346 0xc0
#define PHY_LINK    0x02

/* RxConfig: sin umbral de FIFO, DMA sin límite; aceptar lo que es para
 * nosotros y la difusión (no todo lo que pasa por el cable). */
#define RXCFG_VALUE ((7u << 13) | (7u << 8) | 0x02u | 0x08u)
/* TxConfig: espacio normal entre tramas, DMA sin límite. */
#define TXCFG_VALUE ((3u << 24) | (7u << 8))

/* Descriptores. */
#define D_OWN   (1u << 31)   /* De la tarjeta. */
#define D_EOR   (1u << 30)   /* Último del anillo. */
#define D_FS    (1u << 29)   /* Primer trozo. */
#define D_LS    (1u << 28)   /* Último trozo. */
#define D_LEN   0x3fffu
#define RX_RES  (1u << 21)   /* Error al recibir (CRC, muy corta, muy larga...). */

#define RING    64
#define BUF     2048
#define ETH_MIN 60           /* Trama mínima sin CRC. */
#define FOUR_GIB 0x100000000ull

struct desc {
    uint32_t opts1, opts2;
    uint64_t addr;
};

struct rtl8168 {
    volatile uint8_t *regs;
    volatile struct desc *rx, *tx;
    uint8_t *rx_buf, *tx_buf;
    uint64_t rx_phys, tx_phys, rx_buf_phys, tx_buf_phys;
    unsigned rx_cur, tx_cur;
};

static inline uint8_t r8(struct rtl8168 *r, unsigned o) { return r->regs[o]; }
static inline uint16_t r16(struct rtl8168 *r, unsigned o) { return *(volatile uint16_t *)(r->regs + o); }
static inline uint32_t r32(struct rtl8168 *r, unsigned o) { return *(volatile uint32_t *)(r->regs + o); }
static inline void w8(struct rtl8168 *r, unsigned o, uint8_t v) { r->regs[o] = v; }
static inline void w16(struct rtl8168 *r, unsigned o, uint16_t v) { *(volatile uint16_t *)(r->regs + o) = v; }
static inline void w32(struct rtl8168 *r, unsigned o, uint32_t v) { *(volatile uint32_t *)(r->regs + o) = v; }

/* Los descriptores los lee la tarjeta por DMA: el orden de las escrituras
 * importa (primero dirección y largo, al final OWN). */
#define barrier() __atomic_thread_fence(__ATOMIC_SEQ_CST)

/* Devuelve un descriptor de recepción a la tarjeta. */
static void rx_give(struct rtl8168 *r, unsigned i) {
    r->rx[i].addr = r->rx_buf_phys + (uint64_t)i * BUF;
    r->rx[i].opts2 = 0;
    barrier();
    r->rx[i].opts1 = D_OWN | (i == RING - 1 ? D_EOR : 0) | BUF;
}

static void rings_init(struct rtl8168 *r) {
    for (unsigned i = 0; i < RING; i++) {
        rx_give(r, i);
        r->tx[i].addr = r->tx_buf_phys + (uint64_t)i * BUF;
        r->tx[i].opts2 = 0;
        r->tx[i].opts1 = i == RING - 1 ? D_EOR : 0;
    }
    r->rx_cur = r->tx_cur = 0;
}

static bool rtl_send(struct netif *nif, const void *frame, size_t len) {
    struct rtl8168 *r = nif->driver;
    if (len < 14 || len > NET_FRAME_MAX - 4) return false;
    unsigned i = r->tx_cur;
    if (r->tx[i].opts1 & D_OWN) return false;   /* Anillo lleno: la tarjeta no ha terminado. */
    uint8_t *b = r->tx_buf + (size_t)i * BUF;
    memcpy(b, frame, len);
    if (len < ETH_MIN) {
        memset(b + len, 0, ETH_MIN - len);
        len = ETH_MIN;
    }
    r->tx[i].addr = r->tx_buf_phys + (uint64_t)i * BUF;
    r->tx[i].opts2 = 0;
    barrier();
    r->tx[i].opts1 = D_OWN | D_FS | D_LS | (i == RING - 1 ? D_EOR : 0) | (uint32_t)len;
    barrier();
    w8(r, R_TXPOLL, TXPOLL_NPQ);   /* "Hay algo para mandar." */
    r->tx_cur = (i + 1) % RING;
    return true;
}

static size_t rtl_poll(struct netif *nif, void *buf) {
    struct rtl8168 *r = nif->driver;
    uint16_t isr = r16(r, R_ISR);
    if (isr) w16(r, R_ISR, isr);   /* Borrar avisos (también "anillo lleno"). */
    for (unsigned n = 0; n < RING; n++) {
        unsigned i = r->rx_cur;
        uint32_t s = r->rx[i].opts1;
        if (s & D_OWN) return 0;   /* Nada nuevo. */
        barrier();
        uint32_t len = s & D_LEN;   /* Incluye los 4 bytes del CRC. */
        bool ok = (s & (D_FS | D_LS)) == (D_FS | D_LS) && !(s & RX_RES)
               && len >= 14 + 4 && len <= NET_FRAME_MAX + 4 && len <= BUF;
        size_t flen = 0;
        if (ok) {
            flen = len - 4;
            memcpy(buf, r->rx_buf + (size_t)i * BUF, flen);
        } else {
            nif->rx_dropped++;
        }
        rx_give(r, i);
        r->rx_cur = (i + 1) % RING;
        if (ok) return flen;
    }
    return 0;
}

static bool rtl_link_up(struct netif *nif) {
    struct rtl8168 *r = nif->driver;
    return (r8(r, R_PHYSTATUS) & PHY_LINK) != 0;
}

static const struct netif_ops rtl_ops = {
    .send = rtl_send,
    .poll = rtl_poll,
    .link_up = rtl_link_up,
};

static void hw_start(struct rtl8168 *r) {
    w8(r, R_9346, UNLOCK_9346);
    uint16_t cp = r16(r, R_CPCMD);
    w16(r, R_CPCMD, (uint16_t)(cp & ~((1u << 6) | (1u << 5))));   /* Sin VLAN ni sumas por hardware. */
    w16(r, R_RXMAXSIZE, BUF);
    w8(r, R_MAXTXPKT, 0x3b);
    w32(r, R_TXDESC_HI, (uint32_t)(r->tx_phys >> 32));
    w32(r, R_TXDESC_LO, (uint32_t)r->tx_phys);
    w32(r, R_RXDESC_HI, (uint32_t)(r->rx_phys >> 32));
    w32(r, R_RXDESC_LO, (uint32_t)r->rx_phys);
    w32(r, R_MAR0, 0);       /* Sin multidifusión. */
    w32(r, R_MAR0 + 4, 0);
    w32(r, R_RXCFG, RXCFG_VALUE);
    w32(r, R_TXCFG, TXCFG_VALUE);
    w8(r, R_CMD, CMD_RX | CMD_TX);
    /* Las 8168 quieren la configuración otra vez con todo encendido. */
    w32(r, R_RXCFG, RXCFG_VALUE);
    w32(r, R_TXCFG, TXCFG_VALUE);
    w8(r, R_9346, 0);
    w16(r, R_IMR, 0);        /* Sin interrupciones. */
    w16(r, R_ISR, 0xffff);
}

static const char *model(uint16_t vendor, uint16_t device) {
    if (vendor == 0x10ec && (device == 0x8136)) return "Realtek RTL8101/8102";
    if (vendor == 0x10ec && (device == 0x8168 || device == 0x8161)) return "Realtek RTL8111/8168";
    return "Realtek RTL8169";
}

static bool setup(struct pci_device *d) {
    int bar = -1;
    for (int i = 0; i < 6; i++) {
        if (!d->bar_is_io[i] && d->bar[i] != 0) {
            bar = i;
            break;
        }
    }
    if (bar < 0) return false;
    struct rtl8168 *r = kzalloc(sizeof(*r));
    if (r == NULL) return false;
    pci_enable_bus_master(d);
    r->regs = vmm_map_physical(d->bar[bar], 0x1000, VMM_CACHE_UNCACHED);
    if (r->regs == NULL) {
        kfree(r);
        return false;
    }
    w16(r, R_IMR, 0);
    w8(r, R_CMD, CMD_RESET);
    for (int i = 0; i < 100 && (r8(r, R_CMD) & CMD_RESET); i++) timer_sleep_ms(1);
    if (r8(r, R_CMD) & CMD_RESET) {
        kfree(r);
        return false;
    }
    /* Dos páginas para los anillos (deben ir alineados a 256 bytes) y
     * 64 búferes de 2 KiB para cada lado. Por debajo de 4 GiB: algunas
     * 8169 de PCI no llegan más arriba. */
    uint64_t rings = pmm_alloc_contiguous(2, FOUR_GIB);
    uint64_t bufs = pmm_alloc_contiguous(2 * RING * BUF / PAGE_SIZE, FOUR_GIB);
    if (rings == 0 || bufs == 0) {
        kfree(r);
        return false;
    }
    r->rx_phys = rings;
    r->tx_phys = rings + PAGE_SIZE;
    r->rx = phys_to_virt(r->rx_phys);
    r->tx = phys_to_virt(r->tx_phys);
    r->rx_buf_phys = bufs;
    r->tx_buf_phys = bufs + (uint64_t)RING * BUF;
    r->rx_buf = phys_to_virt(r->rx_buf_phys);
    r->tx_buf = phys_to_virt(r->tx_buf_phys);
    memset(r->tx_buf, 0, (size_t)RING * BUF);
    rings_init(r);
    hw_start(r);
    /* La versión del chip (XID), útil si una tarjeta no funciona. */
    kprintf("Red: %s, version del chip %03x\n", model(d->vendor, d->device), (r32(r, R_TXCFG) >> 20) & 0x7cf);

    uint8_t mac[6];
    for (int i = 0; i < 6; i++) mac[i] = r8(r, R_MAC0 + i);
    if ((mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) == 0 || (mac[0] & 1)) {
        netdrv_random_mac(mac);
    }
    return net_register(&rtl_ops, r, model(d->vendor, d->device), mac) != NULL;
}

/* Las RTL8125 (2,5 gigabit, 10ec:8125) son distintas y no van aquí. */
static const struct { uint16_t vendor, device; } ids[] = {
    { 0x10ec, 0x8168 }, { 0x10ec, 0x8161 }, { 0x10ec, 0x8169 }, { 0x10ec, 0x8167 },
    { 0x10ec, 0x8136 },
    { 0x1186, 0x4300 }, { 0x1186, 0x4302 },   /* D-Link DGE-528T / DGE-530T */
    { 0x1737, 0x1032 },                       /* Linksys */
    { 0x16ec, 0x0116 },                       /* US Robotics */
};

int rtl8168_init(void) {
    int found = 0;
    for (int i = 0; i < pci_device_count(); i++) {
        struct pci_device *d = pci_get(i);
        for (unsigned k = 0; k < sizeof(ids) / sizeof(ids[0]); k++) {
            if (d->vendor == ids[k].vendor && d->device == ids[k].device) {
                if (setup(d)) found++;
                break;
            }
        }
    }
    return found;
}
