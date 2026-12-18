/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Bus PCI: búsqueda de dispositivos (discos, red, vídeo...). */
#ifndef MONE_PCI_H
#define MONE_PCI_H

#include <stdint.h>

struct pci_device {
    uint8_t bus, slot, function;
    uint16_t vendor, device;
    uint8_t class_code, subclass, prog_if;
    uint64_t bar[6];       /* Direcciones físicas (las de 64 bits ya unidas). */
    uint8_t bar_is_io[6];
};

#define PCI_MAX_DEVICES 64

void pci_init(void);
int pci_device_count(void);
struct pci_device *pci_get(int index);

/* Busca el n-ésimo dispositivo (desde 0) con esa clase y subclase, o NULL. */
struct pci_device *pci_find_class(uint8_t class_code, uint8_t subclass, int nth);

/* Activa el acceso a memoria y el acceso directo a memoria (DMA) del dispositivo. */
void pci_enable_bus_master(struct pci_device *dev);

uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void pci_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t value);

/* Nombre legible de la clase, por ejemplo "almacenamiento SATA". */
const char *pci_class_name(const struct pci_device *dev);

#endif
