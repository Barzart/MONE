/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "apic.h"
#include "console.h"
#include "cpu.h"
#include "gdt.h"
#include "interrupts.h"
#include "random.h"
#include "process.h"
#include "usercopy.h"
#include "nt.h"

struct idt_entry {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist;
    uint8_t type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t reserved;
} __attribute__((packed));

struct idtr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

extern const uint64_t isr_stub_table[256];

static struct idt_entry idt[256];
static interrupt_handler handlers[256];

static const char *const exception_names[32] = {
    "division por cero",
    "depuracion",
    "interrupcion no enmascarable (NMI)",
    "punto de ruptura",
    "desbordamiento",
    "fuera de rango",
    "instruccion invalida",
    "dispositivo no disponible",
    "doble fallo",
    "reservada",
    "TSS invalido",
    "segmento no presente",
    "fallo de pila",
    "proteccion general",
    "fallo de pagina",
    "reservada",
    "error de coma flotante x87",
    "comprobacion de alineacion",
    "comprobacion de maquina",
    "error de coma flotante SIMD",
    "virtualizacion",
    "proteccion de control",
    "reservada", "reservada", "reservada", "reservada", "reservada", "reservada",
    "inyeccion del hipervisor",
    "comunicacion VMM",
    "seguridad",
    "reservada",
};

static void set_gate(uint8_t vector, uint64_t handler, uint8_t ist) {
    idt[vector] = (struct idt_entry){
        .offset_low = handler & 0xffff,
        .selector = GDT_KERNEL_CODE,
        .ist = ist,
        .type_attr = 0x8e, /* Presente, anillo 0, puerta de interrupción de 64 bits. */
        .offset_mid = (handler >> 16) & 0xffff,
        .offset_high = handler >> 32,
        .reserved = 0,
    };
}

void idt_init(void) {
    for (int v = 0; v < 256; v++) {
        set_gate((uint8_t)v, isr_stub_table[v], 0);
    }
    set_gate(8, isr_stub_table[8], IST_DOUBLE_FAULT);
    set_gate(2, isr_stub_table[2], IST_NMI);

    struct idtr idtr = { .limit = sizeof(idt) - 1, .base = (uint64_t)idt };
    __asm__ volatile ("lidt %0" : : "m"(idtr) : "memory");
}

void interrupt_register(uint8_t vector, interrupt_handler handler) {
    handlers[vector] = handler;
}

static void dump_registers(const struct interrupt_frame *f) {
    kprintf("  rip=%016lx  cs=%04lx  rflags=%016lx\n", f->rip, f->cs, f->rflags);
    kprintf("  rsp=%016lx  ss=%04lx  error=%016lx\n", f->rsp, f->ss, f->error_code);
    kprintf("  rax=%016lx rbx=%016lx rcx=%016lx\n", f->rax, f->rbx, f->rcx);
    kprintf("  rdx=%016lx rsi=%016lx rdi=%016lx\n", f->rdx, f->rsi, f->rdi);
    kprintf("  rbp=%016lx r8 =%016lx r9 =%016lx\n", f->rbp, f->r8, f->r9);
    kprintf("  r10=%016lx r11=%016lx r12=%016lx\n", f->r10, f->r11, f->r12);
    kprintf("  r13=%016lx r14=%016lx r15=%016lx\n", f->r13, f->r14, f->r15);
}

extern char user_copy_start[], user_copy_end[], user_copy_fault[];

bool usercopy_fixup(uint64_t *rip) {
    if (*rip >= (uint64_t)user_copy_start && *rip < (uint64_t)user_copy_end) {
        *rip = (uint64_t)user_copy_fault;
        return true;
    }
    return false;
}

void interrupt_dispatch(struct interrupt_frame *frame) {
    uint64_t v = frame->vector;

    if (v >= 32) random_add_entropy(v ^ frame->rip);
    if (handlers[v] != NULL) {
        /* El fin de interrupción va antes del manejador: el del temporizador
         * puede cambiar de hilo y no volver aquí hasta mucho después.
         * Las interrupciones siguen desactivadas, así que no hay anidamiento. */
        if (v >= 32 && v != VECTOR_SPURIOUS) {
            lapic_eoi();
        }
        handlers[v](frame);
        if ((frame->cs & 3) == 3) {
            process_user_return(); /* ¿Pidieron terminar o detener este hilo? */
        }
        return;
    }

    if ((v == 14 || v == 13) && (frame->cs & 3) == 0 && usercopy_fixup(&frame->rip)) {
        return; /* Copia de/hacia un programa con una dirección mala. */
    }

    if (v < 32 && (frame->cs & 3) == 3 && process_current()->windows) {
        /* Programa de Windows: la excepción se le entrega para que la atienda. */
        if (nt_exception(frame, v, v == 14 ? read_cr2() : 0)) {
            process_user_return();
            return;
        }
        process_exit(-(int)v - 1);
    }

    if (v < 32 && (frame->cs & 3) == 3) {
        /* Un programa causó la excepción: se termina solo ese programa. */
        struct process *p = process_current();
        kprintf("\nEl programa '%s' (proceso %d) fue detenido: excepcion #%lu (%s)",
                p->name, p->pid, v, exception_names[v]);
        if (v == 14) {
            kprintf(" al acceder a %016lx", read_cr2());
        }
        kprintf(" en rip=%016lx\n", frame->rip);
        process_exit(-(int)v - 1);
    }

    if (v < 32) {
        cpu_disable_interrupts();
        kprintf("\nExcepcion #%lu (%s)\n", v, exception_names[v]);
        if (v == 14) {
            kprintf("  direccion=%016lx (%s, %s, %s)\n", read_cr2(),
                    (frame->error_code & 1) ? "pagina presente" : "pagina no presente",
                    (frame->error_code & 2) ? "escritura" : "lectura",
                    (frame->error_code & 4) ? "modo usuario" : "modo kernel");
        }
        dump_registers(frame);
        kpanic("excepcion no atendida #%lu (%s)", v, exception_names[v]);
    }

    if (v == VECTOR_SPURIOUS) {
        return;
    }

    kprintf("Aviso: interrupcion %lu sin manejador\n", v);
    lapic_eoi();
}
