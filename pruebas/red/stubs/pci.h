#include <stdint.h>
struct pci_device {
    uint8_t bus, slot, function;
    uint16_t vendor, device;
    uint64_t bar[6];
    uint8_t bar_is_io[6];
};
int pci_device_count(void);
struct pci_device *pci_get(int index);
void pci_enable_bus_master(struct pci_device *dev);
