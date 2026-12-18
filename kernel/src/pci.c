/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Acceso a la configuración PCI por los puertos 0xCF8/0xCFC, que existen en
 * todos los PC x86. El acceso por memoria (ECAM) se añadirá cuando haga falta
 * llegar a la configuración extendida. */
#include <stddef.h>
#include <stdint.h>
#include "cpu.h"
#include "pci.h"

static inline void outl(uint16_t port, uint32_t value) {
    __asm__ volatile ("outl %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint32_t inl(uint16_t port) {
    uint32_t value;
    __asm__ volatile ("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static struct pci_device devices[PCI_MAX_DEVICES];
static int count;

static uint32_t address(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    return (1u << 31) | ((uint32_t)bus << 16) | ((uint32_t)slot << 11)
         | ((uint32_t)func << 8) | (offset & 0xfc);
}

uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    outl(0xcf8, address(bus, slot, func, offset));
    return inl(0xcfc);
}

void pci_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t value) {
    outl(0xcf8, address(bus, slot, func, offset));
    outl(0xcfc, value);
}

static void read_bars(struct pci_device *d) {
    uint8_t header = (pci_read32(d->bus, d->slot, d->function, 0x0c) >> 16) & 0x7f;
    if (header != 0) {
        return; /* Puentes PCI: sin BAR que nos interesen. */
    }
    for (int i = 0; i < 6; i++) {
        uint32_t bar = pci_read32(d->bus, d->slot, d->function, 0x10 + i * 4);
        if (bar & 1) {
            d->bar_is_io[i] = 1;
            d->bar[i] = bar & ~0x3u;
        } else if (((bar >> 1) & 3) == 2 && i < 5) {
            uint32_t high = pci_read32(d->bus, d->slot, d->function, 0x10 + (i + 1) * 4);
            d->bar[i] = ((uint64_t)high << 32) | (bar & ~0xfu);
            i++;
        } else {
            d->bar[i] = bar & ~0xfu;
        }
    }
}

static void add_function(uint8_t bus, uint8_t slot, uint8_t func) {
    uint32_t id = pci_read32(bus, slot, func, 0);
    if ((id & 0xffff) == 0xffff || count >= PCI_MAX_DEVICES) {
        return;
    }
    struct pci_device *d = &devices[count++];
    d->bus = bus;
    d->slot = slot;
    d->function = func;
    d->vendor = id & 0xffff;
    d->device = id >> 16;
    uint32_t cls = pci_read32(bus, slot, func, 0x08);
    d->class_code = cls >> 24;
    d->subclass = (cls >> 16) & 0xff;
    d->prog_if = (cls >> 8) & 0xff;
    read_bars(d);
}

void pci_init(void) {
    count = 0;
    for (int bus = 0; bus < 256; bus++) {
        for (int slot = 0; slot < 32; slot++) {
            uint32_t id = pci_read32((uint8_t)bus, (uint8_t)slot, 0, 0);
            if ((id & 0xffff) == 0xffff) {
                continue;
            }
            add_function((uint8_t)bus, (uint8_t)slot, 0);
            uint8_t header = (pci_read32((uint8_t)bus, (uint8_t)slot, 0, 0x0c) >> 16) & 0xff;
            if (header & 0x80) { /* Dispositivo con varias funciones. */
                for (int func = 1; func < 8; func++) {
                    add_function((uint8_t)bus, (uint8_t)slot, (uint8_t)func);
                }
            }
        }
    }
}

int pci_device_count(void) {
    return count;
}

struct pci_device *pci_get(int index) {
    return index >= 0 && index < count ? &devices[index] : NULL;
}

struct pci_device *pci_find_class(uint8_t class_code, uint8_t subclass, int nth) {
    for (int i = 0; i < count; i++) {
        if (devices[i].class_code == class_code && devices[i].subclass == subclass) {
            if (nth-- == 0) {
                return &devices[i];
            }
        }
    }
    return NULL;
}

void pci_enable_bus_master(struct pci_device *dev) {
    uint32_t cmd = pci_read32(dev->bus, dev->slot, dev->function, 0x04);
    cmd |= (1u << 1) | (1u << 2); /* Memoria y bus master. */
    pci_write32(dev->bus, dev->slot, dev->function, 0x04, cmd);
}

const char *pci_class_name(const struct pci_device *d) {
    switch (d->class_code) {
    case 0x01:
        switch (d->subclass) {
        case 0x01: return "almacenamiento IDE";
        case 0x06: return "almacenamiento SATA (AHCI)";
        case 0x08: return "almacenamiento NVMe";
        default:   return "almacenamiento";
        }
    case 0x02: return "red";
    case 0x03: return "video";
    case 0x04: return "multimedia";
    case 0x06: return "puente";
    case 0x0c:
        if (d->subclass == 0x03) return "USB";
        if (d->subclass == 0x05) return "SMBus";
        return "bus serie";
    default:   return "otro";
    }
}
