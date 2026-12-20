/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Escritorio de MONE: fondo, ventanas que se mueven con el mouse, barra de
 * tareas con reloj, y la consola de MONE dentro de una ventana. */
#ifndef MONE_DESKTOP_H
#define MONE_DESKTOP_H

#include <stdbool.h>

struct limine_framebuffer;

/* Guarda la pantalla para el escritorio (se llama al arrancar). */
void desktop_set_framebuffer(struct limine_framebuffer *fb);
/* Abre el escritorio. false (con el motivo en pantalla) si no se puede. */
bool desktop_start(void);
/* Vuelve a la consola de texto a pantalla completa. */
void desktop_stop(void);
bool desktop_active(void);
/* ¿Puede la consola leer el teclado? (Con el escritorio, solo si su
 * ventana está al frente.) */
bool desktop_console_has_focus(void);
/* La consola escribió algo: hay que volver a dibujar. */
void desktop_console_changed(void);

/* Llamadas de ventanas de los programas (MUI_*, ver moneui.h). */
#include <stdint.h>
struct process;
int64_t desktop_ui_call(uint32_t code, uint64_t args);
/* Un programa terminó: se cierran sus ventanas. */
void desktop_process_gone(struct process *p);

#endif
