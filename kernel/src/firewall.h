/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Cortafuegos de MONE: qué programas pueden usar la red. */
#ifndef MONE_FIREWALL_H
#define MONE_FIREWALL_H

#include <stdbool.h>

struct process;

/* Carga las reglas del disco (/configuracion/cortafuegos.txt). Después de users_init. */
void firewall_init(void);

/* ¿El programa tiene prohibida la red? (Bloqueado por nombre, o hijo de uno bloqueado.) */
bool firewall_denies(const struct process *p);

/* Al crear un proceso: ¿hereda el bloqueo de su padre? */
bool firewall_inherits_block(const struct process *parent);

/* Comando de la consola: "cortafuegos [bloquear|permitir <programa>]". */
void firewall_cmd(char *args);

#endif
