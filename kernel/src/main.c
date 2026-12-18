/* Punto de entrada del kernel de MONE.
 *
 * Hito 1: arrancar con Limine desde BIOS o UEFI y escribir "Hola, MONE"
 * en la pantalla (framebuffer) y en el puerto serie.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <limine.h>
#include <flanterm.h>
#include <flanterm_backends/fb.h>
#include "serial.h"

/* Peticiones al cargador Limine. */
__attribute__((used, section(".limine_requests")))
static volatile uint64_t limine_base_revision[] = LIMINE_BASE_REVISION(6);

__attribute__((used, section(".limine_requests")))
static volatile struct limine_framebuffer_request framebuffer_request = {
    .id = LIMINE_FRAMEBUFFER_REQUEST_ID,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_bootloader_info_request bootloader_request = {
    .id = LIMINE_BOOTLOADER_INFO_REQUEST_ID,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_firmware_type_request firmware_request = {
    .id = LIMINE_FIRMWARE_TYPE_REQUEST_ID,
    .revision = 0
};

__attribute__((used, section(".limine_requests_start")))
static volatile uint64_t limine_requests_start_marker[] = LIMINE_REQUESTS_START_MARKER;

__attribute__((used, section(".limine_requests_end")))
static volatile uint64_t limine_requests_end_marker[] = LIMINE_REQUESTS_END_MARKER;

static struct flanterm_context *term;

/* Escribe en el puerto serie y, si hay pantalla, también en ella. */
static void kprint(const char *s) {
    serial_write(s);
    if (term != NULL) {
        /* La terminal necesita "\r\n" para volver al inicio de la línea. */
        for (; *s != '\0'; s++) {
            if (*s == '\n') {
                flanterm_write(term, "\r", 1);
            }
            flanterm_write(term, s, 1);
        }
    }
}

static __attribute__((noreturn)) void halt(void) {
    for (;;) {
        __asm__ volatile ("cli; hlt");
    }
}

static const char *firmware_name(void) {
    if (firmware_request.response == NULL) {
        return "desconocido";
    }
    switch (firmware_request.response->firmware_type) {
    case LIMINE_FIRMWARE_TYPE_X86BIOS:
        return "BIOS";
    case LIMINE_FIRMWARE_TYPE_EFI32:
        return "UEFI (32 bits)";
    case LIMINE_FIRMWARE_TYPE_EFI64:
        return "UEFI (64 bits)";
    default:
        return "desconocido";
    }
}

void kmain(void) {
    serial_init();

    if (!LIMINE_BASE_REVISION_SUPPORTED(limine_base_revision)) {
        serial_write("MONE: el cargador no admite la revision del protocolo Limine\n");
        halt();
    }

    if (framebuffer_request.response != NULL
     && framebuffer_request.response->framebuffer_count > 0) {
        struct limine_framebuffer *fb = framebuffer_request.response->framebuffers[0];
        term = flanterm_fb_init(
            NULL, NULL,
            fb->address, fb->width, fb->height, fb->pitch,
            fb->red_mask_size, fb->red_mask_shift,
            fb->green_mask_size, fb->green_mask_shift,
            fb->blue_mask_size, fb->blue_mask_shift,
            NULL,
            NULL, NULL,
            NULL, NULL,
            NULL, NULL,
            NULL, 0, 0, 1,
            0, 0,
            16,
            FLANTERM_FB_ROTATE_0,
            true
        );
    }

    kprint("Hola, MONE\n");
    kprint("Firmware: ");
    kprint(firmware_name());
    kprint("\n");
    if (bootloader_request.response != NULL) {
        kprint("Cargador: ");
        kprint(bootloader_request.response->name);
        kprint(" ");
        kprint(bootloader_request.response->version);
        kprint("\n");
    }
    if (term == NULL) {
        kprint("Aviso: no hay framebuffer, solo salida serie\n");
    }
    kprint("MONE: arranque completo\n");

    halt();
}
