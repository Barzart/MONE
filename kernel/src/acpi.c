/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stddef.h>
#include <stdint.h>
#include "acpi.h"
#include "console.h"
#include "pmm.h"
#include "vmm.h"

int memcmp(const void *a, const void *b, size_t n);

struct rsdp {
    char signature[8];
    uint8_t checksum;
    char oem_id[6];
    uint8_t revision;
    uint32_t rsdt_address;
    /* ACPI 2.0 y posteriores. */
    uint32_t length;
    uint64_t xsdt_address;
    uint8_t extended_checksum;
    uint8_t reserved[3];
} __attribute__((packed));

struct sdt_header {
    char signature[4];
    uint32_t length;
    uint8_t revision;
    uint8_t checksum;
    char oem_id[6];
    char oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
} __attribute__((packed));

struct acpi_info acpi;

static const struct sdt_header *map_table(uint64_t phys) {
    const struct sdt_header *h = vmm_map_physical(phys, sizeof(struct sdt_header), VMM_CACHE_WRITE_BACK);
    return vmm_map_physical(phys, h->length, VMM_CACHE_WRITE_BACK);
}

static bool checksum_ok(const void *data, uint32_t length) {
    uint8_t sum = 0;
    const uint8_t *p = data;
    for (uint32_t i = 0; i < length; i++) {
        sum += p[i];
    }
    return sum == 0;
}

static const struct sdt_header *find_table(const struct rsdp *rsdp, const char *signature) {
    bool use_xsdt = rsdp->revision >= 2 && rsdp->xsdt_address != 0;
    const struct sdt_header *root = map_table(use_xsdt ? rsdp->xsdt_address : rsdp->rsdt_address);
    uint32_t entry_size = use_xsdt ? 8 : 4;
    uint32_t count = (root->length - sizeof(struct sdt_header)) / entry_size;
    const uint8_t *entries = (const uint8_t *)root + sizeof(struct sdt_header);

    for (uint32_t i = 0; i < count; i++) {
        uint64_t phys;
        if (use_xsdt) {
            const uint8_t *e = entries + i * 8;
            phys = 0;
            for (int b = 7; b >= 0; b--) {
                phys = (phys << 8) | e[b];
            }
        } else {
            const uint8_t *e = entries + i * 4;
            phys = (uint64_t)e[0] | ((uint64_t)e[1] << 8) | ((uint64_t)e[2] << 16) | ((uint64_t)e[3] << 24);
        }
        const struct sdt_header *h = map_table(phys);
        if (memcmp(h->signature, signature, 4) == 0 && checksum_ok(h, h->length)) {
            return h;
        }
    }
    return NULL;
}

static void parse_madt(const struct sdt_header *madt) {
    const uint8_t *base = (const uint8_t *)madt;
    acpi.lapic_address = *(const uint32_t *)(base + 36);

    uint32_t offset = 44;
    while (offset + 2 <= madt->length) {
        uint8_t type = base[offset];
        uint8_t len = base[offset + 1];
        if (len < 2 || offset + len > madt->length) {
            break;
        }
        const uint8_t *e = base + offset;
        switch (type) {
        case 0: /* Procesador con APIC local. */
            if (*(const uint32_t *)(e + 4) & 1) {
                acpi.cpu_count++;
            }
            break;
        case 1: /* APIC de E/S. */
            if (acpi.ioapic_count < ACPI_MAX_IOAPICS) {
                struct acpi_ioapic *io = &acpi.ioapics[acpi.ioapic_count++];
                io->id = e[2];
                io->address = *(const uint32_t *)(e + 4);
                io->gsi_base = *(const uint32_t *)(e + 8);
            }
            break;
        case 2: /* Redirección de una IRQ ISA. */
            if (acpi.override_count < ACPI_MAX_OVERRIDES) {
                struct acpi_override *o = &acpi.overrides[acpi.override_count++];
                o->irq = e[3];
                o->gsi = *(const uint32_t *)(e + 4);
                o->flags = *(const uint16_t *)(e + 8);
            }
            break;
        case 5: /* Dirección de 64 bits del APIC local. */
            acpi.lapic_address = *(const uint64_t *)(e + 4);
            break;
        case 9: /* Procesador con x2APIC. */
            if (*(const uint32_t *)(e + 8) & 1) {
                acpi.cpu_count++;
            }
            break;
        default:
            break;
        }
        offset += len;
    }
}

bool acpi_init(uint64_t rsdp_addr) {
    uint64_t phys = rsdp_addr >= hhdm_offset ? rsdp_addr - hhdm_offset : rsdp_addr;
    const struct rsdp *rsdp = vmm_map_physical(phys, sizeof(struct rsdp), VMM_CACHE_WRITE_BACK);
    if (memcmp(rsdp->signature, "RSD PTR ", 8) != 0 || !checksum_ok(rsdp, 20)) {
        return false;
    }

    const struct sdt_header *madt = find_table(rsdp, "APIC");
    if (madt == NULL) {
        return false;
    }
    parse_madt(madt);
    return acpi.ioapic_count > 0;
}
