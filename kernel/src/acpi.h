/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Lectura de las tablas ACPI necesarias para las interrupciones (MADT). */
#ifndef MONE_ACPI_H
#define MONE_ACPI_H

#include <stdbool.h>
#include <stdint.h>

#define ACPI_MAX_IOAPICS   8
#define ACPI_MAX_OVERRIDES 16

struct acpi_ioapic {
    uint8_t id;
    uint32_t address;
    uint32_t gsi_base;
};

/* Una IRQ ISA que el firmware conectó a otra entrada (GSI) o con otra polaridad. */
struct acpi_override {
    uint8_t irq;
    uint32_t gsi;
    uint16_t flags;
};

struct acpi_info {
    uint64_t lapic_address;
    int ioapic_count;
    struct acpi_ioapic ioapics[ACPI_MAX_IOAPICS];
    int override_count;
    struct acpi_override overrides[ACPI_MAX_OVERRIDES];
    int cpu_count;
};

extern struct acpi_info acpi;

/* rsdp: dirección que entrega Limine (virtual en el mapa directo o física). */
bool acpi_init(uint64_t rsdp);

#endif
