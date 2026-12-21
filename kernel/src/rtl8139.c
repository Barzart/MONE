/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Tarjeta de red Realtek RTL8139 (y 8100/8130): muy común en PC de los
 * años 2000 y emulada por QEMU, VirtualBox y otros. Es una de las
 * tarjetas que interesan para el "modo PC vieja".
 *
 * Funciona por puertos de E/S. Recibe en un anillo de 8 KiB (más 1,5 KiB
 * de margen, modo WRAP: una trama nunca queda partida) y manda con sus 4
 * búferes de envío. Solo entiende direcciones de 32 bits: la memoria se
 * pide por debajo de 4 GiB. Cada trama del anillo trae su largo, que se
 * revisa antes de copiarla; si el anillo parece roto, se reinicia. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cpu.h"
#include "heap.h"
#include "net.h"
#include "netdrv.h"
#include "pci.h"
#include "pmm.h"
#include "timer.h"

void *memcpy(void *dest, const void *src, size_t n);

#define IDR0    0x00
#define TSD0    0x10
#define TSAD0   0x20
#define RBSTART 0x30
#define CR      0x37
#define CAPR    0x38
#define IMR     0x3c
#define ISR     0x3e
#define TCR     0x40
#define RCR     0x44
#define CONFIG1 0x52
#define MSR     0x58

#define CR_BUFE 0x01
#define CR_TE   0x04
#define CR_RE   0x08
#define CR_RST  0x10
#define TSD_OWN (1u << 13)
#define MSR_LINKB 0x04

#define RX_RING   8192
#define RX_ALLOC  (RX_RING + 16 + 1536)   /* 3 páginas */
#define RX_OK     0x0001
#define FOUR_GIB  0x100000000ull

static inline void outw(uint16_t port, uint16_t v) { __asm__ volatile ("outw %0, %1" : : "a"(v), "Nd"(port)); }
static inline void outl(uint16_t port, uint32_t v) { __asm__ volatile ("outl %0, %1" : : "a"(v), "Nd"(port)); }
static inline uint32_t inl(uint16_t port) { uint32_t v; __asm__ volatile ("inl %1, %0" : "=a"(v) : "Nd"(port)); return v; }

struct rtl {
    uint16_t io;
    uint8_t *rx;
    uint32_t rx_phys;
    uint32_t rx_off;
    uint8_t *tx[4];
    uint32_t tx_phys[4];
    bool tx_busy[4];
    int tx_next;
};

static void start_rx(struct rtl *r) {
    outb(r->io + CR, CR_TE);                       /* Receptor apagado... */
    outl(r->io + RBSTART, r->rx_phys);
    /* Aceptar: para nosotros (APM), difusión (AB); WRAP; DMA sin límite. */
    outl(r->io + RCR, (1u << 1) | (1u << 3) | (1u << 7) | (7u << 8) | (7u << 13));
    r->rx_off = 0;
    outw(r->io + CAPR, (uint16_t)(0 - 16));
    outb(r->io + CR, CR_TE | CR_RE);               /* ...y encendido de nuevo. */
}

static bool rtl_send(struct netif *nif, const void *frame, size_t len) {
    struct rtl *r = nif->driver;
    int i = r->tx_next;
    if (len > 1792) return false;
    if (r->tx_busy[i] && !(inl(r->io + TSD0 + i * 4) & TSD_OWN)) {
        return false;   /* Ese búfer todavía se está mandando. */
    }
    memcpy(r->tx[i], frame, len);
    outl(r->io + TSAD0 + i * 4, r->tx_phys[i]);
    outl(r->io + TSD0 + i * 4, (uint32_t)len);     /* Al escribir el largo, OWN=0: empieza. */
    r->tx_busy[i] = true;
    r->tx_next = (i + 1) % 4;
    return true;
}

static size_t rtl_poll(struct netif *nif, void *buf) {
    struct rtl *r = nif->driver;
    outw(r->io + ISR, 0xffff);   /* Borrar avisos (también el de anillo lleno). */
    if (inb(r->io + CR) & CR_BUFE) return 0;
    uint8_t *p = r->rx + r->rx_off;
    uint16_t status = (uint16_t)(p[0] | (p[1] << 8));
    uint16_t len = (uint16_t)(p[2] | (p[3] << 8));   /* Incluye los 4 bytes del CRC. */
    if (!(status & RX_OK) || len < 14 + 4 || len > NET_FRAME_MAX + 4) {
        nif->rx_dropped++;
        start_rx(r);   /* Anillo en mal estado: empezar de nuevo (como hace Linux). */
        return 0;
    }
    size_t flen = len - 4u;
    memcpy(buf, p + 4, flen);   /* Con WRAP la trama sigue de corrido tras los 8 KiB. */
    r->rx_off = (r->rx_off + len + 4u + 3u) & ~3u;
    r->rx_off %= RX_RING;
    outw(r->io + CAPR, (uint16_t)(r->rx_off - 16));
    return flen;
}

static bool rtl_link_up(struct netif *nif) {
    struct rtl *r = nif->driver;
    return !(inb(r->io + MSR) & MSR_LINKB);
}

static const struct netif_ops rtl_ops = {
    .send = rtl_send,
    .poll = rtl_poll,
    .link_up = rtl_link_up,
};

static bool setup(struct pci_device *d) {
    if (!d->bar_is_io[0] || d->bar[0] == 0 || d->bar[0] > 0xffff) return false;
    struct rtl *r = kzalloc(sizeof(*r));
    if (r == NULL) return false;
    r->io = (uint16_t)d->bar[0];
    /* Activar E/S por puertos y bus master. */
    uint32_t cmd = pci_read32(d->bus, d->slot, d->function, 0x04);
    pci_write32(d->bus, d->slot, d->function, 0x04, cmd | 1u | (1u << 2));

    outb(r->io + CONFIG1, 0);   /* Encender. */
    outb(r->io + CR, CR_RST);
    for (int i = 0; i < 100 && (inb(r->io + CR) & CR_RST); i++) timer_sleep_ms(1);
    if (inb(r->io + CR) & CR_RST) {
        kfree(r);
        return false;
    }
    uint64_t rx = pmm_alloc_contiguous((RX_ALLOC + PAGE_SIZE - 1) / PAGE_SIZE, FOUR_GIB);
    uint64_t tx = pmm_alloc_contiguous(2, FOUR_GIB);
    if (rx == 0 || tx == 0) {
        kfree(r);
        return false;
    }
    r->rx = phys_to_virt(rx);
    r->rx_phys = (uint32_t)rx;
    for (int i = 0; i < 4; i++) {
        r->tx_phys[i] = (uint32_t)(tx + (uint64_t)i * 2048);
        r->tx[i] = (uint8_t *)phys_to_virt(tx) + i * 2048;
    }
    outw(r->io + IMR, 0);           /* Sin interrupciones: se revisa desde el hilo de la red. */
    outb(r->io + CR, CR_TE | CR_RE);
    outl(r->io + TCR, (6u << 8));   /* DMA de envío de 1 KiB. */
    start_rx(r);

    uint8_t mac[6];
    for (int i = 0; i < 6; i++) mac[i] = inb(r->io + IDR0 + i);
    if ((mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) == 0 || (mac[0] & 1)) {
        netdrv_random_mac(mac);
    }
    return net_register(&rtl_ops, r, "Realtek RTL8139", mac) != NULL;
}

int rtl8139_init(void) {
    int found = 0;
    for (int i = 0; i < pci_device_count(); i++) {
        struct pci_device *d = pci_get(i);
        if (d->vendor == 0x10ec && (d->device == 0x8139 || d->device == 0x8138) && setup(d)) {
            found++;
        }
        /* Otras marcas con el mismo chip. */
        if ((d->vendor == 0x1186 && d->device == 0x1300) || (d->vendor == 0x1113 && d->device == 0x1211)) {
            if (setup(d)) found++;
        }
    }
    return found;
}
