/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stdint.h>
#include "apic.h"
#include "cpu.h"
#include "interrupts.h"
#include "keyboard.h"

#define PS2_DATA    0x60
#define PS2_STATUS  0x64
#define PS2_COMMAND 0x64

#define BUFFER_SIZE 128

static volatile char buffer[BUFFER_SIZE];
static volatile uint32_t head, tail;
static bool shift, caps_lock;

/* Distribución de EE. UU., juego de códigos 1. Las distribuciones de otros
 * idiomas (incluida la española) se añadirán como tablas aparte. */
static const char normal_map[0x3a] = {
    0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    0, '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,
    '*', 0, ' ',
};

static const char shift_map[0x3a] = {
    0, 27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    0, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    0, '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0,
    '*', 0, ' ',
};

static void push(char c) {
    uint32_t next = (head + 1) % BUFFER_SIZE;
    if (next != tail) {
        buffer[head] = c;
        head = next;
    }
}

static void on_key(struct interrupt_frame *frame) {
    (void)frame;
    uint8_t code = inb(PS2_DATA);

    switch (code) {
    case 0x2a: case 0x36: shift = true; return;   /* Mayúsculas pulsada. */
    case 0xaa: case 0xb6: shift = false; return;  /* Mayúsculas soltada. */
    case 0x3a: caps_lock = !caps_lock; return;    /* Bloq Mayús. */
    default: break;
    }
    if (code & 0x80 || code >= sizeof(normal_map)) {
        return; /* Tecla soltada o sin carácter. */
    }

    char c = shift ? shift_map[code] : normal_map[code];
    if (caps_lock && c >= 'a' && c <= 'z') {
        c = (char)(c - 'a' + 'A');
    } else if (caps_lock && c >= 'A' && c <= 'Z') {
        c = (char)(c - 'A' + 'a');
    }
    if (c != 0) {
        push(c);
    }
}

static bool wait_input_empty(void) {
    for (int i = 0; i < 100000; i++) {
        if ((inb(PS2_STATUS) & 0x02) == 0) {
            return true;
        }
    }
    return false;
}

static bool wait_output_full(void) {
    for (int i = 0; i < 100000; i++) {
        if (inb(PS2_STATUS) & 0x01) {
            return true;
        }
    }
    return false;
}

void keyboard_init(void) {
    /* Vaciar datos pendientes. */
    while (inb(PS2_STATUS) & 0x01) {
        (void)inb(PS2_DATA);
    }

    /* Activar la interrupción del primer puerto y la traducción al juego 1. */
    if (wait_input_empty()) {
        outb(PS2_COMMAND, 0x20);
        if (wait_output_full()) {
            uint8_t config = inb(PS2_DATA);
            config |= 0x01 | 0x40;
            config &= (uint8_t)~0x10; /* Reloj del teclado activo. */
            if (wait_input_empty()) {
                outb(PS2_COMMAND, 0x60);
                if (wait_input_empty()) {
                    outb(PS2_DATA, config);
                }
            }
        }
    }

    interrupt_register(VECTOR_KEYBOARD, on_key);
    ioapic_route_irq(1, VECTOR_KEYBOARD);
}

char keyboard_read_char(void) {
    if (head == tail) {
        return 0;
    }
    char c = buffer[tail];
    tail = (tail + 1) % BUFFER_SIZE;
    return c;
}
