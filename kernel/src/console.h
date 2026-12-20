/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Consola del kernel: escribe a la vez en el puerto serie y en la pantalla. */
#ifndef MONE_CONSOLE_H
#define MONE_CONSOLE_H

#include <stdarg.h>
#include <stdbool.h>

struct limine_framebuffer;

/* Activa la salida en pantalla. Sin llamarla, solo se usa el puerto serie. */
bool console_init_framebuffer(struct limine_framebuffer *fb);

void console_putc(char c);

/* Manda la salida a otra terminal (la ventana de la consola del escritorio).
 * NULL vuelve a la pantalla de texto completa. */
struct flanterm_context;
void console_set_redirect(struct flanterm_context *ctx);
void console_write(const char *s);

/* printf reducido: %s %c %d %i %u %x %X %p %% con ancho, relleno con 0 y l, ll, z. */
void kprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void kvprintf(const char *fmt, va_list args);

/* Bloquea la consola (desactiva interrupciones) y devuelve el estado anterior. */
#include <stdint.h>
uint64_t console_lock(void);
void console_unlock(uint64_t flags);

/* Detiene el sistema mostrando un mensaje de error. */
__attribute__((noreturn)) void kpanic(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
