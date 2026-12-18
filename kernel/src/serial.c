/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdint.h>
#include "cpu.h"
#include "serial.h"

#define COM1 0x3f8

void serial_init(void) {
    outb(COM1 + 1, 0x00); /* Sin interrupciones. */
    outb(COM1 + 3, 0x80); /* Activar DLAB para fijar la velocidad. */
    outb(COM1 + 0, 0x01); /* Divisor 1: 115200 baudios. */
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03); /* 8 bits, sin paridad, 1 bit de parada. */
    outb(COM1 + 2, 0xc7); /* FIFO activada. */
    outb(COM1 + 4, 0x03); /* DTR y RTS. */
}

void serial_putc(char c) {
    while ((inb(COM1 + 5) & 0x20) == 0) {
        /* Esperar a que el transmisor esté libre. */
    }
    outb(COM1, (uint8_t)c);
}

void serial_write(const char *s) {
    for (; *s != '\0'; s++) {
        if (*s == '\n') {
            serial_putc('\r');
        }
        serial_putc(*s);
    }
}
