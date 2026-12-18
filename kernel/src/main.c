/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Punto de entrada del kernel de MONE.
 *
 * Orden de arranque: consola, tablas del procesador (GDT e IDT), memoria
 * física, tablas de páginas propias, montículo, ACPI, APIC, temporizador y
 * teclado. Después, un intérprete mínimo que repite lo que se escribe.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <limine.h>
#include "acpi.h"
#include "apic.h"
#include "console.h"
#include "cpu.h"
#include "gdt.h"
#include "heap.h"
#include "interrupts.h"
#include "keyboard.h"
#include "pmm.h"
#include "timer.h"
#include "vmm.h"

/* Peticiones al cargador Limine. */
__attribute__((used, section(".limine_requests")))
static volatile uint64_t limine_base_revision[] = LIMINE_BASE_REVISION(6);

#define REQUEST(type, name, id_macro) \
    __attribute__((used, section(".limine_requests"))) \
    static volatile struct type name = { .id = id_macro, .revision = 0 }

REQUEST(limine_framebuffer_request, framebuffer_request, LIMINE_FRAMEBUFFER_REQUEST_ID);
REQUEST(limine_bootloader_info_request, bootloader_request, LIMINE_BOOTLOADER_INFO_REQUEST_ID);
REQUEST(limine_firmware_type_request, firmware_request, LIMINE_FIRMWARE_TYPE_REQUEST_ID);
REQUEST(limine_memmap_request, memmap_request, LIMINE_MEMMAP_REQUEST_ID);
REQUEST(limine_hhdm_request, hhdm_request, LIMINE_HHDM_REQUEST_ID);
REQUEST(limine_executable_address_request, kernel_address_request, LIMINE_EXECUTABLE_ADDRESS_REQUEST_ID);
REQUEST(limine_rsdp_request, rsdp_request, LIMINE_RSDP_REQUEST_ID);

__attribute__((used, section(".limine_requests_start")))
static volatile uint64_t limine_requests_start_marker[] = LIMINE_REQUESTS_START_MARKER;

__attribute__((used, section(".limine_requests_end")))
static volatile uint64_t limine_requests_end_marker[] = LIMINE_REQUESTS_END_MARKER;

static const char *firmware_name(void) {
    if (firmware_request.response == NULL) {
        return "desconocido";
    }
    switch (firmware_request.response->firmware_type) {
    case LIMINE_FIRMWARE_TYPE_X86BIOS: return "BIOS";
    case LIMINE_FIRMWARE_TYPE_EFI32:   return "UEFI (32 bits)";
    case LIMINE_FIRMWARE_TYPE_EFI64:   return "UEFI (64 bits)";
    default:                           return "desconocido";
    }
}

static void on_breakpoint(struct interrupt_frame *frame) {
    (void)frame;
    kprintf("  Excepcion de prueba (int3) atendida\n");
}

/* Comprobaciones rápidas de que cada pieza funciona antes de seguir. */
static void self_test_memory(void) {
    uint64_t free_before = pmm_free_pages();
    uint64_t a = pmm_alloc_page();
    uint64_t b = pmm_alloc_page();
    if (a == 0 || b == 0 || a == b) {
        kpanic("prueba de memoria fisica fallida");
    }
    pmm_free_page(a);
    pmm_free_page(b);
    if (pmm_free_pages() != free_before) {
        kpanic("la memoria fisica no se devolvio bien");
    }

    void *blocks[64];
    for (int i = 0; i < 64; i++) {
        blocks[i] = kmalloc((size_t)(i + 1) * 100);
        if (blocks[i] == NULL) {
            kpanic("kmalloc devolvio NULL en la prueba");
        }
        ((uint8_t *)blocks[i])[0] = (uint8_t)i;
    }
    for (int i = 0; i < 64; i += 2) {
        kfree(blocks[i]);
    }
    void *big = kmalloc(256 * 1024);
    if (big == NULL) {
        kpanic("kmalloc no pudo ampliar el monticulo");
    }
    for (int i = 1; i < 64; i += 2) {
        if (((uint8_t *)blocks[i])[0] != (uint8_t)i) {
            kpanic("el monticulo corrompio un bloque");
        }
        kfree(blocks[i]);
    }
    kfree(big);
    kprintf("  Memoria: prueba de reserva y liberacion OK\n");
}

static void shell(void) {
    char line[256];
    size_t len = 0;
    kprintf("\nEscribe algo y pulsa Intro:\n> ");
    for (;;) {
        char c = keyboard_read_char();
        if (c == 0) {
            cpu_halt();
            continue;
        }
        if (c == '\n') {
            line[len] = '\0';
            kprintf("\nEscribiste: %s\n> ", line);
            len = 0;
        } else if (c == '\b') {
            if (len > 0) {
                /* Borrar un carácter entero: en UTF-8, la ñ o la á ocupan dos bytes. */
                while (len > 0 && ((uint8_t)line[len - 1] & 0xc0) == 0x80) {
                    len--;
                }
                if (len > 0) {
                    len--;
                }
                kprintf("\b \b");
            }
        } else if (len + 1 < sizeof(line) && ((uint8_t)c >= ' ')) {
            line[len++] = c;
            console_putc(c);
        }
    }
}

void kmain(void) {
    if (framebuffer_request.response != NULL
     && framebuffer_request.response->framebuffer_count > 0) {
        console_init_framebuffer(framebuffer_request.response->framebuffers[0]);
    }

    kprintf("Hola, MONE\n");
    kprintf("Firmware: %s\n", firmware_name());
    if (bootloader_request.response != NULL) {
        kprintf("Cargador: %s %s\n", bootloader_request.response->name,
                bootloader_request.response->version);
    }

    if (!LIMINE_BASE_REVISION_SUPPORTED(limine_base_revision)) {
        kpanic("el cargador no admite la revision 6 del protocolo Limine");
    }
    if (memmap_request.response == NULL || hhdm_request.response == NULL
     || kernel_address_request.response == NULL) {
        kpanic("el cargador no entrego el mapa de memoria");
    }

    gdt_init();
    idt_init();
    interrupt_register(3, on_breakpoint);
    kprintf("Procesador: GDT, TSS e IDT cargadas\n");
    __asm__ volatile ("int3");

    pmm_init(memmap_request.response, hhdm_request.response->offset);

    uint64_t fb_virt = 0, fb_size = 0;
    if (framebuffer_request.response != NULL
     && framebuffer_request.response->framebuffer_count > 0) {
        struct limine_framebuffer *fb = framebuffer_request.response->framebuffers[0];
        fb_virt = (uint64_t)fb->address;
        fb_size = fb->pitch * fb->height;
    }
    vmm_init(memmap_request.response,
             kernel_address_request.response->physical_base,
             kernel_address_request.response->virtual_base,
             fb_virt, fb_size);
    heap_init();
    kprintf("Memoria: %lu MiB de RAM, %lu MiB libres, tablas de paginas propias\n",
            (uint64_t)(pmm_total_pages() * PAGE_SIZE / (1024 * 1024)),
            (uint64_t)(pmm_free_pages() * PAGE_SIZE / (1024 * 1024)));
    self_test_memory();

    if (rsdp_request.response == NULL
     || !acpi_init((uint64_t)rsdp_request.response->address)) {
        kpanic("no se encontraron las tablas ACPI de interrupciones");
    }
    apic_init();
    kprintf("Interrupciones: APIC local %u%s, %d APIC de E/S, %d procesadores\n",
            lapic_id(), apic_is_x2apic() ? " (x2APIC)" : "",
            acpi.ioapic_count, acpi.cpu_count);

    timer_init();
    keyboard_init();
    cpu_enable_interrupts();

    uint64_t start = timer_ticks();
    timer_sleep_ms(500);
    uint64_t elapsed = timer_ticks() - start;
    if (elapsed < TIMER_HZ / 2) {
        kpanic("el temporizador no avanza (%lu pulsos)", elapsed);
    }
    kprintf("Temporizador: OK (%lu Hz)\n", (uint64_t)TIMER_HZ);
    kprintf("Teclado: %s\n", keyboard_layout_name());
    kprintf("MONE: arranque completo\n");

    shell();
}
