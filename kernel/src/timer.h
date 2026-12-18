/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Reloj del sistema: cuenta interrupciones periódicas del temporizador. */
#ifndef MONE_TIMER_H
#define MONE_TIMER_H

#include <stdint.h>

#define TIMER_HZ 100

void timer_init(void);

/* Pulsos desde el arranque del temporizador (TIMER_HZ por segundo). */
uint64_t timer_ticks(void);

/* Duerme el hilo actual; el procesador atiende a otros mientras tanto. */
void timer_sleep_ms(uint64_t ms);

#endif
