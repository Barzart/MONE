/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Controladores de interrupciones: APIC local (por procesador) y APIC de E/S. */
#ifndef MONE_APIC_H
#define MONE_APIC_H

#include <stdint.h>

/* Desactiva los PIC 8259 antiguos y activa el APIC local de este procesador. */
void apic_init(void);

/* Envía una IRQ ISA (0 a 15) al vector indicado de este procesador. */
void ioapic_route_irq(uint8_t irq, uint8_t vector);

/* Fin de interrupción: se llama al terminar cada interrupción de hardware. */
void lapic_eoi(void);

uint32_t lapic_id(void);

/* Programa el temporizador del APIC local en modo periódico a la frecuencia dada. */
void lapic_timer_start(uint32_t hz, uint8_t vector);

/* x2APIC = 1 si el firmware dejó el APIC en modo x2APIC. */
int apic_is_x2apic(void);

#endif
