/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Punto de entrada del kernel de MONE.
 *
 * Orden de arranque: consola, tablas del procesador (GDT e IDT), memoria
 * física, tablas de páginas propias, montículo, ACPI, APIC, planificador,
 * llamadas al sistema, temporizador, teclado, bus PCI, discos, archivos y red.
 * Después se prueban varios programas a la vez y se abre la consola.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <limine.h>
#include "acpi.h"
#include "ahci.h"
#include "nvme.h"
#include "block.h"
#include "apic.h"
#include "console.h"
#include "desktop.h"
#include "firewall.h"
#include "wificmd.h"
#include "cpu.h"
#include "gdt.h"
#include "heap.h"
#include "interrupts.h"
#include "keyboard.h"
#include "mouse.h"
#include "net.h"
#include "pci.h"
#include "pmm.h"
#include "random.h"
#include "process.h"
#include "programs.h"
#include "sched.h"
#include "shell.h"
#include "syscall.h"
#include "timer.h"
#include "vfs.h"
#include "vmm.h"
#include "security.h"
#include "users.h"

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

static struct process *start_program(const char *name) {
    const struct program *prog = program_find(name);
    if (prog == NULL) {
        kpanic("falta el programa incluido '%s'", name);
    }
    struct process *p = process_spawn(prog->name, prog->start, (size_t)(prog->end - prog->start));
    if (p == NULL) {
        kpanic("no se pudo cargar el programa '%s'", name);
    }
    return p;
}

/* Lanza a la vez dos contadores, un cálculo sin pausas, un saludo y un
 * programa que falla, y comprueba que todos terminan como se espera. */
static void self_test_processes(void) {
    kprintf("Procesos: lanzando 5 programas a la vez\n");
    uint64_t switches_before = sched_switches();
    struct process *a = start_program("contador");
    struct process *b = start_program("contador");
    struct process *c = start_program("calculo");
    struct process *h = start_program("hola");
    struct process *f = start_program("falla");

    int ra = process_wait(a);
    int rb = process_wait(b);
    int rc = process_wait(c);
    int rh = process_wait(h);
    int rf = process_wait(f);
    if (ra != a->pid || rb != b->pid || rc != 0 || rh != 0) {
        kpanic("un programa termino con un codigo inesperado (%d %d %d %d)", ra, rb, rc, rh);
    }
    if (rf != -15) {
        kpanic("el programa 'falla' no fue detenido por el fallo de pagina (%d)", rf);
    }
    kprintf("Procesos: OK (%lu cambios de contexto)\n", sched_switches() - switches_before);
}

/* Sin protección de pila: aquí se elige su valor secreto, y kmain nunca vuelve. */
__attribute__((no_stack_protector)) void kmain(void) {
    security_early_init();
    if (framebuffer_request.response != NULL
     && framebuffer_request.response->framebuffer_count > 0) {
        console_init_framebuffer(framebuffer_request.response->framebuffers[0]);
        desktop_set_framebuffer(framebuffer_request.response->framebuffers[0]);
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
    security_init();
    kprintf("Seguridad: kernel en %016lx (direccion al azar en cada arranque)\n",
            kernel_address_request.response->virtual_base);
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

    sched_init();
    syscall_init();
    timer_init();
    keyboard_init();
    mouse_init();
    random_init();
    cpu_enable_interrupts();

    uint64_t start = timer_ticks();
    timer_sleep_ms(500);
    uint64_t elapsed = timer_ticks() - start;
    if (elapsed < TIMER_HZ / 2) {
        kpanic("el temporizador no avanza (%lu pulsos)", elapsed);
    }
    kprintf("Temporizador: OK (%lu Hz)\n", (uint64_t)TIMER_HZ);
    kprintf("Teclado: %s\n", keyboard_layout_name());
    self_test_processes();

    pci_init();
    kprintf("PCI: %d dispositivos\n", pci_device_count());
    int disks = ahci_init();
    disks += nvme_init();
    for (int i = 0; i < block_count(); i++) {
        struct block_device *d = block_get(i);
        uint64_t mib = d->sector_count * d->sector_size / (1024 * 1024);
        if (d->parent == NULL) {
            kprintf("Disco: %s, %lu MiB, %s\n", d->name, mib, d->model);
        } else {
            kprintf("  Particion: %s, %lu MiB, %s\n", d->name, mib, d->partition_type);
        }
    }
    if (disks == 0) {
        kprintf("Disco: no se encontro ningun disco SATA ni NVMe\n");
    }
    if (vfs_init() > 0) {
        for (int i = 0; i < vfs_mount_count(); i++) {
            kprintf("Archivos: %s montado en %s\n", vfs_mount_description(i), vfs_mount_path(i));
        }
    } else {
        kprintf("Archivos: no hay ningun volumen FAT ni NTFS\n");
    }
    net_init();
    users_init();
    firewall_init();
    wifi_saved_init();
    kprintf("MONE: arranque completo\n");

    shell_run();
}
