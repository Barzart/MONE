/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stddef.h>
#include <stdint.h>
#include <limine.h>
#include <flanterm.h>
#include <flanterm_backends/fb.h>
#include "console.h"
#include "desktop.h"
#include "cpu.h"
#include "serial.h"

static struct flanterm_context *term;
/* Con el escritorio abierto, el texto va a la terminal de su ventana. */
static struct flanterm_context *redirect;

void console_set_redirect(struct flanterm_context *ctx) {
    uint64_t flags = console_lock();
    redirect = ctx;
    if (ctx == NULL && term != NULL) {
        flanterm_full_refresh(term); /* Volver a pintar la pantalla de texto. */
    }
    console_unlock(flags);
}

bool console_init_framebuffer(struct limine_framebuffer *fb) {
    if (fb == NULL || fb->bpp != 32) {
        return false;
    }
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
    return term != NULL;
}

void console_putc(char c) {
    if (c == '\n') {
        serial_putc('\r');
    }
    serial_putc(c);
    struct flanterm_context *t = redirect != NULL ? redirect : term;
    if (t != NULL) {
        /* La terminal necesita "\r\n" para volver al inicio de la línea. */
        if (c == '\n') {
            flanterm_write(t, "\r", 1);
        }
        flanterm_write(t, &c, 1);
        if (t == redirect) desktop_console_changed();
    }
}

void console_write(const char *s) {
    for (; *s != '\0'; s++) {
        console_putc(*s);
    }
}

static void print_unsigned(uint64_t value, unsigned base, bool upper, int width, char pad) {
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char buf[32];
    int len = 0;
    do {
        buf[len++] = digits[value % base];
        value /= base;
    } while (value != 0);
    for (int i = len; i < width; i++) {
        console_putc(pad);
    }
    while (len > 0) {
        console_putc(buf[--len]);
    }
}

void kvprintf(const char *fmt, va_list args) {
    for (; *fmt != '\0'; fmt++) {
        if (*fmt != '%') {
            console_putc(*fmt);
            continue;
        }
        fmt++;

        char pad = ' ';
        bool left = false;
        if (*fmt == '-') {
            left = true;
            fmt++;
        }
        if (*fmt == '0') {
            pad = '0';
            fmt++;
        }
        int width = 0;
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }
        int longs = 0;
        while (*fmt == 'l' || *fmt == 'z') {
            longs++;
            fmt++;
        }

        switch (*fmt) {
        case 's': {
            const char *s = va_arg(args, const char *);
            if (s == NULL) {
                s = "(null)";
            }
            int n = 0;
            for (const char *q = s; *q != '\0'; q++) {
                if (((uint8_t)*q & 0xc0) != 0x80) {
                    n++; /* Contar caracteres, no bytes UTF-8. */
                }
            }
            if (!left) {
                for (int i = n; i < width; i++) console_putc(' ');
            }
            console_write(s);
            if (left) {
                for (int i = n; i < width; i++) console_putc(' ');
            }
            break;
        }
        case 'c':
            console_putc((char)va_arg(args, int));
            break;
        case 'd':
        case 'i': {
            int64_t v = longs > 0 ? va_arg(args, int64_t) : va_arg(args, int);
            if (v < 0) {
                console_putc('-');
                print_unsigned((uint64_t)(-(v + 1)) + 1, 10, false, width > 0 ? width - 1 : 0, pad);
            } else {
                print_unsigned((uint64_t)v, 10, false, width, pad);
            }
            break;
        }
        case 'u': {
            uint64_t v = longs > 0 ? va_arg(args, uint64_t) : va_arg(args, unsigned);
            print_unsigned(v, 10, false, width, pad);
            break;
        }
        case 'x':
        case 'X': {
            uint64_t v = longs > 0 ? va_arg(args, uint64_t) : va_arg(args, unsigned);
            print_unsigned(v, 16, *fmt == 'X', width, pad);
            break;
        }
        case 'p':
            console_write("0x");
            print_unsigned((uint64_t)va_arg(args, void *), 16, false, 16, '0');
            break;
        case '%':
            console_putc('%');
            break;
        case '\0':
            return;
        default:
            console_putc('%');
            console_putc(*fmt);
            break;
        }
    }
}

uint64_t console_lock(void) {
    uint64_t flags;
    __asm__ volatile ("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

void console_unlock(uint64_t flags) {
    if (flags & 0x200) {
        __asm__ volatile ("sti" : : : "memory");
    }
}

void kprintf(const char *fmt, ...) {
    /* Sin interrupciones mientras se escribe, para que los mensajes de
     * distintos hilos no se mezclen a mitad de línea. */
    uint64_t flags = console_lock();
    va_list args;
    va_start(args, fmt);
    kvprintf(fmt, args);
    va_end(args);
    console_unlock(flags);
}

void kpanic(const char *fmt, ...) {
    cpu_disable_interrupts();
    console_write("\nPANICO DEL KERNEL: ");
    va_list args;
    va_start(args, fmt);
    kvprintf(fmt, args);
    va_end(args);
    console_write("\nEl sistema se ha detenido.\n");
    cpu_halt_forever();
}
