/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "acpi.h"
#include "apic.h"
#include "console.h"
#include "cpu.h"
#include "vmm.h"

#define IA32_APIC_BASE_MSR 0x1b
#define APIC_BASE_X2APIC   (1ULL << 10)
#define APIC_BASE_ENABLE   (1ULL << 11)

/* Registros del APIC local (desplazamiento en modo xAPIC). */
#define LAPIC_ID          0x020
#define LAPIC_TPR         0x080
#define LAPIC_EOI         0x0b0
#define LAPIC_SVR         0x0f0
#define LAPIC_LVT_TIMER   0x320
#define LAPIC_TIMER_INIT  0x380
#define LAPIC_TIMER_COUNT 0x390
#define LAPIC_TIMER_DIV   0x3e0

#define LVT_MASKED        (1u << 16)
#define LVT_TIMER_PERIODIC (1u << 17)

static volatile uint32_t *lapic_mmio;
static bool x2apic;

static uint32_t lapic_read(uint32_t reg) {
    if (x2apic) {
        return (uint32_t)rdmsr(0x800 + (reg >> 4));
    }
    return lapic_mmio[reg / 4];
}

static void lapic_write(uint32_t reg, uint32_t value) {
    if (x2apic) {
        wrmsr(0x800 + (reg >> 4), value);
        return;
    }
    lapic_mmio[reg / 4] = value;
}

static void pic_disable(void) {
    /* Reubicar los vectores de los PIC fuera de las excepciones (0x20-0x2f)
     * y enmascarar todas sus líneas: MONE usa los APIC. */
    outb(0x20, 0x11); io_wait();
    outb(0xa0, 0x11); io_wait();
    outb(0x21, 0x20); io_wait();
    outb(0xa1, 0x28); io_wait();
    outb(0x21, 0x04); io_wait();
    outb(0xa1, 0x02); io_wait();
    outb(0x21, 0x01); io_wait();
    outb(0xa1, 0x01); io_wait();
    outb(0x21, 0xff);
    outb(0xa1, 0xff);
}

void apic_init(void) {
    pic_disable();

    uint64_t base = rdmsr(IA32_APIC_BASE_MSR);
    x2apic = (base & APIC_BASE_X2APIC) != 0;
    if (!(base & APIC_BASE_ENABLE)) {
        wrmsr(IA32_APIC_BASE_MSR, base | APIC_BASE_ENABLE);
    }
    if (!x2apic) {
        uint64_t phys = acpi.lapic_address != 0 ? acpi.lapic_address : (base & 0xffffff000ULL);
        lapic_mmio = vmm_map_physical(phys, 0x1000, VMM_CACHE_UNCACHED);
    }

    lapic_write(LAPIC_TPR, 0);
    lapic_write(LAPIC_SVR, 0x100 | 0xff); /* Activado por software, vector espurio 0xff. */
}

void lapic_eoi(void) {
    lapic_write(LAPIC_EOI, 0);
}

uint32_t lapic_id(void) {
    uint32_t id = lapic_read(LAPIC_ID);
    return x2apic ? id : id >> 24;
}

int apic_is_x2apic(void) {
    return x2apic;
}

/* --- APIC de E/S --- */

static uint32_t ioapic_read(volatile uint32_t *io, uint32_t reg) {
    io[0] = reg;
    return io[4];
}

static void ioapic_write(volatile uint32_t *io, uint32_t reg, uint32_t value) {
    io[0] = reg;
    io[4] = value;
}

void ioapic_route_irq(uint8_t irq, uint8_t vector) {
    uint32_t gsi = irq;
    uint16_t flags = 0;
    for (int i = 0; i < acpi.override_count; i++) {
        if (acpi.overrides[i].irq == irq) {
            gsi = acpi.overrides[i].gsi;
            flags = acpi.overrides[i].flags;
            break;
        }
    }

    for (int i = 0; i < acpi.ioapic_count; i++) {
        struct acpi_ioapic *info = &acpi.ioapics[i];
        volatile uint32_t *io = vmm_map_physical(info->address, 0x20, VMM_CACHE_UNCACHED);
        uint32_t entries = ((ioapic_read(io, 1) >> 16) & 0xff) + 1;
        if (gsi < info->gsi_base || gsi >= info->gsi_base + entries) {
            continue;
        }

        uint32_t low = vector;
        if ((flags & 0x3) == 0x3) {
            low |= 1u << 13; /* Activa en nivel bajo. */
        }
        if (((flags >> 2) & 0x3) == 0x3) {
            low |= 1u << 15; /* Disparo por nivel. */
        }
        uint32_t index = 0x10 + 2 * (gsi - info->gsi_base);
        ioapic_write(io, index + 1, lapic_id() << 24);
        ioapic_write(io, index, low);
        return;
    }
    kprintf("Aviso: ningun APIC de E/S atiende la IRQ %u\n", irq);
}

/* --- Temporizador --- */

/* Mide cuántos pulsos del temporizador del APIC caben en 10 ms usando el
 * canal 2 del PIT, que funciona a 1.193.182 Hz. */
static uint32_t calibrate_ticks_per_10ms(void) {
    const uint16_t pit_count = 11932;

    uint8_t gate = inb(0x61);
    outb(0x61, (gate & ~0x02) | 0x01);  /* Puerta del canal 2 activa, altavoz apagado. */
    outb(0x43, 0xb0);                   /* Canal 2, byte bajo y alto, modo 0. */
    outb(0x42, pit_count & 0xff);
    outb(0x42, pit_count >> 8);

    lapic_write(LAPIC_TIMER_DIV, 0x3);  /* Dividir entre 16. */
    lapic_write(LAPIC_LVT_TIMER, LVT_MASKED);

    /* Reiniciar el conteo del PIT bajando y subiendo la puerta. */
    gate = inb(0x61) & ~0x01;
    outb(0x61, gate);
    outb(0x61, gate | 0x01);
    lapic_write(LAPIC_TIMER_INIT, 0xffffffff);

    uint32_t spins = 0;
    while ((inb(0x61) & 0x20) == 0) {
        if (++spins > 100000000u) {
            kpanic("el PIT no responde al calibrar el temporizador");
        }
    }
    uint32_t elapsed = 0xffffffff - lapic_read(LAPIC_TIMER_COUNT);
    lapic_write(LAPIC_TIMER_INIT, 0);
    return elapsed;
}

void lapic_timer_start(uint32_t hz, uint8_t vector) {
    uint32_t per_10ms = calibrate_ticks_per_10ms();
    uint32_t initial = (uint32_t)((uint64_t)per_10ms * 100 / hz);
    if (initial == 0) {
        initial = 1;
    }
    lapic_write(LAPIC_TIMER_DIV, 0x3);
    lapic_write(LAPIC_LVT_TIMER, vector | LVT_TIMER_PERIODIC);
    lapic_write(LAPIC_TIMER_INIT, initial);
}
