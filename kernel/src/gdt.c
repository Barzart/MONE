/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stddef.h>
#include <stdint.h>
#include "gdt.h"

struct tss {
    uint32_t reserved0;
    uint64_t rsp[3];
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} __attribute__((packed));

struct gdtr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

#define EMERGENCY_STACK_SIZE 16384

static uint8_t double_fault_stack[EMERGENCY_STACK_SIZE] __attribute__((aligned(16)));
static uint8_t nmi_stack[EMERGENCY_STACK_SIZE] __attribute__((aligned(16)));

static struct tss tss;

/* 0x00 nulo, 0x08 código kernel, 0x10 datos kernel, 0x18 reservado (código usuario
 * de 32 bits, no se usa), 0x20 datos usuario, 0x28 código usuario, 0x30 TSS (16 bytes). */
static uint64_t gdt[8];

static uint64_t segment(uint8_t access, uint8_t flags) {
    /* Base 0 y límite máximo; en modo largo solo importan el acceso y las banderas. */
    return 0x000000000000ffffULL
         | ((uint64_t)access << 40)
         | ((uint64_t)(flags | 0x0f) << 48);
}

void gdt_init(void) {
    gdt[0] = 0;
    gdt[1] = segment(0x9a, 0x20); /* Código kernel: presente, anillo 0, ejecutable, 64 bits. */
    gdt[2] = segment(0x92, 0x00); /* Datos kernel. */
    gdt[3] = 0;
    gdt[4] = segment(0xf2, 0x00); /* Datos usuario, anillo 3. */
    gdt[5] = segment(0xfa, 0x20); /* Código usuario, anillo 3, 64 bits. */

    tss.ist[IST_DOUBLE_FAULT - 1] = (uint64_t)(double_fault_stack + EMERGENCY_STACK_SIZE);
    tss.ist[IST_NMI - 1] = (uint64_t)(nmi_stack + EMERGENCY_STACK_SIZE);
    tss.iomap_base = sizeof(tss);

    uint64_t base = (uint64_t)&tss;
    uint64_t limit = sizeof(tss) - 1;
    gdt[6] = (limit & 0xffff)
           | ((base & 0xffffff) << 16)
           | (0x89ULL << 40) /* TSS disponible de 64 bits, presente. */
           | (((limit >> 16) & 0xf) << 48)
           | (((base >> 24) & 0xff) << 56);
    gdt[7] = base >> 32;

    struct gdtr gdtr = { .limit = sizeof(gdt) - 1, .base = (uint64_t)gdt };

    __asm__ volatile (
        "lgdt %0\n\t"
        /* Recargar CS con un salto lejano a través de la pila. */
        "pushq %1\n\t"
        "leaq 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n"
        "1:\n\t"
        "movw %2, %%ax\n\t"
        "movw %%ax, %%ds\n\t"
        "movw %%ax, %%es\n\t"
        "movw %%ax, %%ss\n\t"
        "xorw %%ax, %%ax\n\t"
        "movw %%ax, %%fs\n\t"
        "movw %%ax, %%gs\n\t"
        "movw %3, %%ax\n\t"
        "ltr %%ax\n\t"
        :
        : "m"(gdtr), "i"(GDT_KERNEL_CODE), "i"(GDT_KERNEL_DATA), "i"(GDT_TSS)
        : "rax", "memory"
    );
}

void gdt_set_kernel_stack(uint64_t rsp0) {
    tss.rsp[0] = rsp0;
}
