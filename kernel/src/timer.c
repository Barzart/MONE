/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdint.h>
#include "apic.h"
#include "cpu.h"
#include "interrupts.h"
#include "timer.h"

static volatile uint64_t ticks;

static void on_tick(struct interrupt_frame *frame) {
    (void)frame;
    ticks++;
}

void timer_init(void) {
    interrupt_register(VECTOR_TIMER, on_tick);
    lapic_timer_start(TIMER_HZ, VECTOR_TIMER);
}

uint64_t timer_ticks(void) {
    return ticks;
}

void timer_sleep_ms(uint64_t ms) {
    uint64_t target = ticks + (ms * TIMER_HZ + 999) / 1000;
    while (ticks < target) {
        cpu_halt();
    }
}
