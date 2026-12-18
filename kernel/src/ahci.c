/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Controlador AHCI con una sola orden a la vez por disco y espera activa.
 * Es sencillo y suficiente para empezar; las colas de órdenes (NCQ) y las
 * interrupciones vendrán cuando el rendimiento importe. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ahci.h"
#include "block.h"
#include "console.h"
#include "heap.h"
#include "pci.h"
#include "pmm.h"
#include "sched.h"
#include "vmm.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

/* Registros generales del controlador. */
#define HBA_CAP   0x00
#define HBA_GHC   0x04
#define HBA_PI    0x0c
#define HBA_CAP2  0x24
#define HBA_BOHC  0x28
#define GHC_AE    (1u << 31)

/* Registros de cada puerto (desplazamiento desde 0x100 + 0x80 * puerto). */
#define PX_CLB  0x00
#define PX_CLBU 0x04
#define PX_FB   0x08
#define PX_FBU  0x0c
#define PX_IS   0x10
#define PX_IE   0x14
#define PX_CMD  0x18
#define PX_TFD  0x20
#define PX_SIG  0x24
#define PX_SSTS 0x28
#define PX_SERR 0x30
#define PX_CI   0x38

#define CMD_ST  (1u << 0)
#define CMD_FRE (1u << 4)
#define CMD_FR  (1u << 14)
#define CMD_CR  (1u << 15)

#define TFD_ERR (1u << 0)
#define TFD_DRQ (1u << 3)
#define TFD_BSY (1u << 7)
#define IS_TFES (1u << 30)

#define SIG_SATA 0x00000101

#define ATA_IDENTIFY       0xec
#define ATA_READ_DMA_EXT   0x25
#define ATA_WRITE_DMA_EXT  0x35
#define ATA_FLUSH_EXT      0xea

#define DMA_PAGES          16                       /* 64 KiB por orden. */
#define SECTORS_PER_CMD    (DMA_PAGES * PAGE_SIZE / 512)

struct ahci_port {
    volatile uint8_t *regs;
    uint64_t mem_phys;            /* Lista de órdenes, FIS recibidos y tabla de órdenes. */
    uint64_t dma_phys[DMA_PAGES]; /* Páginas para los datos. */
    volatile bool busy;
    struct block_device dev;
};

static inline uint32_t rd(volatile uint8_t *base, uint32_t reg) {
    return *(volatile uint32_t *)(base + reg);
}

static inline void wr(volatile uint8_t *base, uint32_t reg, uint32_t value) {
    *(volatile uint32_t *)(base + reg) = value;
}

static bool wait_clear(volatile uint8_t *base, uint32_t reg, uint32_t mask) {
    for (uint32_t i = 0; i < 50000000u; i++) {
        if ((rd(base, reg) & mask) == 0) {
            return true;
        }
    }
    return false;
}

static bool port_stop(volatile uint8_t *p) {
    wr(p, PX_CMD, rd(p, PX_CMD) & ~CMD_ST);
    if (!wait_clear(p, PX_CMD, CMD_CR)) return false;
    wr(p, PX_CMD, rd(p, PX_CMD) & ~CMD_FRE);
    return wait_clear(p, PX_CMD, CMD_FR);
}

static void lock(struct ahci_port *port) {
    for (;;) {
        uint64_t flags = console_lock(); /* Solo desactiva interrupciones. */
        if (!port->busy) {
            port->busy = true;
            console_unlock(flags);
            return;
        }
        console_unlock(flags);
        thread_yield();
    }
}

static void unlock(struct ahci_port *port) {
    port->busy = false;
}

/* Prepara y lanza una orden ATA en la ranura 0 y espera a que termine. */
static bool issue(struct ahci_port *port, uint8_t command, uint64_t lba, uint32_t sectors,
                  uint32_t bytes, bool write) {
    volatile uint8_t *p = port->regs;
    uint8_t *mem = phys_to_virt(port->mem_phys);
    uint32_t *header = (uint32_t *)mem;              /* Cabecera de la ranura 0. */
    uint8_t *table = mem + 0x800;                    /* Tabla de la orden. */

    if (!wait_clear(p, PX_TFD, TFD_BSY | TFD_DRQ)) {
        return false;
    }
    wr(p, PX_IS, 0xffffffff);

    uint32_t prdt_count = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    memset(table, 0, 0x80 + 16 * DMA_PAGES);
    header[0] = 5 /* FIS de 5 palabras */ | (write ? (1u << 6) : 0) | (prdt_count << 16);
    header[1] = 0;
    header[2] = (uint32_t)(port->mem_phys + 0x800);
    header[3] = (uint32_t)((port->mem_phys + 0x800) >> 32);

    uint8_t *fis = table;
    fis[0] = 0x27;               /* FIS de anfitrión a dispositivo. */
    fis[1] = 0x80;               /* Es una orden. */
    fis[2] = command;
    fis[4] = (uint8_t)lba;
    fis[5] = (uint8_t)(lba >> 8);
    fis[6] = (uint8_t)(lba >> 16);
    fis[7] = 1u << 6;            /* Modo LBA. */
    fis[8] = (uint8_t)(lba >> 24);
    fis[9] = (uint8_t)(lba >> 32);
    fis[10] = (uint8_t)(lba >> 40);
    fis[12] = (uint8_t)sectors;
    fis[13] = (uint8_t)(sectors >> 8);

    uint32_t remaining = bytes;
    for (uint32_t i = 0; i < prdt_count; i++) {
        uint32_t *prd = (uint32_t *)(table + 0x80 + i * 16);
        uint32_t chunk = remaining < PAGE_SIZE ? remaining : (uint32_t)PAGE_SIZE;
        prd[0] = (uint32_t)port->dma_phys[i];
        prd[1] = (uint32_t)(port->dma_phys[i] >> 32);
        prd[2] = 0;
        prd[3] = chunk - 1;
        remaining -= chunk;
    }

    __asm__ volatile ("" : : : "memory");
    wr(p, PX_CI, 1);
    for (uint32_t i = 0; i < 100000000u; i++) {
        if (rd(p, PX_IS) & IS_TFES) {
            return false;
        }
        if ((rd(p, PX_CI) & 1) == 0) {
            return (rd(p, PX_TFD) & TFD_ERR) == 0;
        }
    }
    return false;
}

static bool ahci_rw(struct block_device *dev, uint64_t lba, uint32_t count, void *buf, bool write) {
    struct ahci_port *port = dev->driver_data;
    uint8_t *data = buf;
    bool ok = true;
    lock(port);
    while (count > 0 && ok) {
        uint32_t n = count < SECTORS_PER_CMD ? count : SECTORS_PER_CMD;
        uint32_t bytes = n * 512;
        if (write) {
            for (uint32_t off = 0; off < bytes; off += PAGE_SIZE) {
                uint32_t chunk = bytes - off < PAGE_SIZE ? bytes - off : (uint32_t)PAGE_SIZE;
                memcpy(phys_to_virt(port->dma_phys[off / PAGE_SIZE]), data + off, chunk);
            }
        }
        ok = issue(port, write ? ATA_WRITE_DMA_EXT : ATA_READ_DMA_EXT, lba, n, bytes, write);
        if (ok && !write) {
            for (uint32_t off = 0; off < bytes; off += PAGE_SIZE) {
                uint32_t chunk = bytes - off < PAGE_SIZE ? bytes - off : (uint32_t)PAGE_SIZE;
                memcpy(data + off, phys_to_virt(port->dma_phys[off / PAGE_SIZE]), chunk);
            }
        }
        lba += n;
        count -= n;
        data += bytes;
    }
    if (ok && write) {
        ok = issue(port, ATA_FLUSH_EXT, 0, 0, 0, false);
    }
    unlock(port);
    return ok;
}

static bool ahci_read(struct block_device *dev, uint64_t lba, uint32_t count, void *buf) {
    return ahci_rw(dev, lba, count, buf, false);
}

static bool ahci_write(struct block_device *dev, uint64_t lba, uint32_t count, const void *buf) {
    return ahci_rw(dev, lba, count, (void *)buf, true);
}

static const struct block_ops ahci_ops = { .read = ahci_read, .write = ahci_write };

static bool port_setup(struct ahci_port *port) {
    volatile uint8_t *p = port->regs;
    if (!port_stop(p)) {
        return false;
    }
    port->mem_phys = pmm_alloc_page();
    if (port->mem_phys == 0) {
        return false;
    }
    for (int i = 0; i < DMA_PAGES; i++) {
        port->dma_phys[i] = pmm_alloc_page();
        if (port->dma_phys[i] == 0) {
            return false;
        }
    }
    wr(p, PX_CLB, (uint32_t)port->mem_phys);
    wr(p, PX_CLBU, (uint32_t)(port->mem_phys >> 32));
    wr(p, PX_FB, (uint32_t)(port->mem_phys + 0x400));
    wr(p, PX_FBU, (uint32_t)((port->mem_phys + 0x400) >> 32));
    wr(p, PX_SERR, 0xffffffff);
    wr(p, PX_IS, 0xffffffff);
    wr(p, PX_IE, 0); /* Sin interrupciones: se consulta el estado. */

    wr(p, PX_CMD, rd(p, PX_CMD) | CMD_FRE);
    if (!wait_clear(p, PX_TFD, TFD_BSY | TFD_DRQ)) {
        return false;
    }
    wr(p, PX_CMD, rd(p, PX_CMD) | CMD_ST);
    return true;
}

static bool identify(struct ahci_port *port) {
    if (!issue(port, ATA_IDENTIFY, 0, 0, 512, false)) {
        return false;
    }
    const uint16_t *id = phys_to_virt(port->dma_phys[0]);
    /* El modelo viene con los bytes de cada palabra intercambiados. */
    for (int i = 0; i < 20; i++) {
        port->dev.model[i * 2] = (char)(id[27 + i] >> 8);
        port->dev.model[i * 2 + 1] = (char)(id[27 + i] & 0xff);
    }
    port->dev.model[40] = '\0';
    for (int i = 39; i >= 0 && port->dev.model[i] == ' '; i--) {
        port->dev.model[i] = '\0';
    }
    if (id[83] & (1u << 10)) {
        port->dev.sector_count = (uint64_t)id[100] | ((uint64_t)id[101] << 16)
                               | ((uint64_t)id[102] << 32) | ((uint64_t)id[103] << 48);
    } else {
        port->dev.sector_count = (uint64_t)id[60] | ((uint64_t)id[61] << 16);
    }
    port->dev.sector_size = 512;
    return port->dev.sector_count > 0;
}

int ahci_init(void) {
    int found = 0;
    for (int n = 0;; n++) {
        struct pci_device *pci = pci_find_class(0x01, 0x06, n);
        if (pci == NULL) {
            break;
        }
        if (pci->prog_if != 0x01 || pci->bar[5] == 0) {
            continue;
        }
        pci_enable_bus_master(pci);
        volatile uint8_t *hba = vmm_map_physical(pci->bar[5], 0x1100, VMM_CACHE_UNCACHED);

        /* Pedir el control al firmware si este lo conserva. */
        if (rd(hba, HBA_CAP2) & 1) {
            wr(hba, HBA_BOHC, rd(hba, HBA_BOHC) | (1u << 1));
            wait_clear(hba, HBA_BOHC, 1u << 0);
        }
        wr(hba, HBA_GHC, rd(hba, HBA_GHC) | GHC_AE);

        uint32_t implemented = rd(hba, HBA_PI);
        for (int i = 0; i < 32; i++) {
            if (!(implemented & (1u << i))) {
                continue;
            }
            volatile uint8_t *p = hba + 0x100 + i * 0x80;
            uint32_t ssts = rd(p, PX_SSTS);
            if ((ssts & 0xf) != 3 || ((ssts >> 8) & 0xf) != 1 || rd(p, PX_SIG) != SIG_SATA) {
                continue; /* Sin disco, en reposo, o una unidad de CD (ATAPI). */
            }
            struct ahci_port *port = kzalloc(sizeof(*port));
            if (port == NULL) {
                break;
            }
            port->regs = p;
            port->dev.ops = &ahci_ops;
            port->dev.driver_data = port;
            if (!port_setup(port) || !identify(port)) {
                kprintf("Aviso: el disco SATA del puerto %d no responde\n", i);
                continue;
            }
            block_register_disk(&port->dev);
            found++;
        }
    }
    return found;
}
