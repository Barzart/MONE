/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Controlador del mouse PS/2: segundo puerto del controlador 8042, IRQ 12.
 * Cada movimiento llega como un paquete de 3 bytes (4 con rueda). */
#include "apic.h"
#include "console.h"
#include "cpu.h"
#include "interrupts.h"
#include "mouse.h"

#define PS2_DATA    0x60
#define PS2_STATUS  0x64
#define PS2_COMMAND 0x64
#define STATUS_OUTPUT 0x01
#define STATUS_INPUT  0x02
#define STATUS_AUX    0x20

static volatile struct mouse_state state;
static int32_t max_x = 639, max_y = 479;
static bool present;
static uint8_t packet[4];
static int packet_len = 3, packet_pos;

static bool wait_input_empty(void) {
    for (int i = 0; i < 100000; i++) {
        if ((inb(PS2_STATUS) & STATUS_INPUT) == 0) return true;
    }
    return false;
}

static bool wait_output_full(void) {
    for (int i = 0; i < 100000; i++) {
        if (inb(PS2_STATUS) & STATUS_OUTPUT) return true;
    }
    return false;
}

static bool controller(uint8_t cmd) {
    if (!wait_input_empty()) return false;
    outb(PS2_COMMAND, cmd);
    return true;
}

/* Manda un byte al mouse y espera su respuesta (0xfa = entendido). */
static bool send(uint8_t value) {
    for (int tries = 0; tries < 3; tries++) {
        if (!controller(0xd4) || !wait_input_empty()) return false;
        outb(PS2_DATA, value);
        if (!wait_output_full()) return false;
        uint8_t r = inb(PS2_DATA);
        if (r == 0xfa) return true;
        if (r != 0xfe) return false; /* 0xfe: repetir. */
    }
    return false;
}

static bool read_reply(uint8_t *out) {
    if (!wait_output_full()) return false;
    *out = inb(PS2_DATA);
    return true;
}

/* Cambios de botones que el escritorio todavía no vio. Si dibujar una
 * pantalla tarda, un clic entero (apretar y soltar) puede pasar entre dos
 * lecturas; esta cola hace que no se pierda. */
#define CLICK_QUEUE 32
static struct mouse_state clicks[CLICK_QUEUE];
static unsigned click_head, click_count;

static int32_t clamp(int32_t v, int32_t lo, int32_t hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

static void on_packet(void) {
    uint8_t b0 = packet[0];
    if (b0 & 0xc0) return; /* Desborde: el movimiento no es fiable. */
    int32_t dx = (int32_t)packet[1] - ((b0 << 4) & 0x100);
    int32_t dy = (int32_t)packet[2] - ((b0 << 3) & 0x100);
    state.x = clamp(state.x + dx, 0, max_x);
    state.y = clamp(state.y - dy, 0, max_y); /* En PS/2, hacia arriba es positivo. */
    uint8_t buttons = b0 & 0x07;
    if (buttons != state.buttons && click_count < CLICK_QUEUE) {
        struct mouse_state *c = &clicks[(click_head + click_count) % CLICK_QUEUE];
        c->x = state.x;
        c->y = state.y;
        c->buttons = buttons;
        c->wheel = state.wheel;
        c->events = state.events + 1;
        click_count++;
    }
    state.buttons = buttons;
    if (packet_len == 4) {
        int8_t z = (int8_t)(packet[3] << 4) >> 4; /* 4 bits con signo. */
        state.wheel += z;
    }
    state.events++;
}

static void on_irq(struct interrupt_frame *frame) {
    (void)frame;
    /* Puede haber varios bytes; solo los del mouse (bit AUX). */
    for (int i = 0; i < 8; i++) {
        uint8_t st = inb(PS2_STATUS);
        if (!(st & STATUS_OUTPUT)) break;
        if (!(st & STATUS_AUX)) break; /* Es del teclado: lo lee su manejador. */
        uint8_t b = inb(PS2_DATA);
        if (packet_pos == 0 && !(b & 0x08)) continue; /* El primer byte siempre tiene el bit 3: resincronizar. */
        packet[packet_pos++] = b;
        if (packet_pos == packet_len) {
            packet_pos = 0;
            uint64_t flags = console_lock(); /* Que mouse_get no lea a medias. */
            on_packet();
            console_unlock(flags);
        }
    }
}

bool mouse_init(void) {
    /* Se llama con las interrupciones desactivadas, después del teclado. */
    if (!controller(0xa8)) return false;            /* Activar el segundo puerto. */
    if (!controller(0x20) || !wait_output_full()) return false;
    uint8_t config = inb(PS2_DATA);
    config |= 0x02;                                  /* Interrupción del segundo puerto. */
    config &= (uint8_t)~0x20;                        /* Reloj del segundo puerto activo. */
    if (!controller(0x60) || !wait_input_empty()) return false;
    outb(PS2_DATA, config);

    if (!send(0xf6)) return false;                   /* Valores por omisión. */
    /* Rueda (IntelliMouse): frecuencias 200, 100 y 80 y luego pedir el tipo. */
    uint8_t id = 0;
    if (send(0xf3) && send(200) && send(0xf3) && send(100) && send(0xf3) && send(80)
        && send(0xf2) && read_reply(&id) && id == 3) {
        packet_len = 4;
    }
    if (!send(0xf4)) return false;                   /* Empezar a mandar movimientos. */
    while (inb(PS2_STATUS) & STATUS_OUTPUT) (void)inb(PS2_DATA);

    state.x = max_x / 2;
    state.y = max_y / 2;
    interrupt_register(VECTOR_MOUSE, on_irq);
    ioapic_route_irq(12, VECTOR_MOUSE);
    present = true;
    kprintf("Mouse: PS/2%s\n", packet_len == 4 ? " con rueda" : "");
    return true;
}

bool mouse_present(void) {
    return present;
}

void mouse_set_bounds(int32_t width, int32_t height) {
    uint64_t flags = console_lock();
    max_x = width > 0 ? width - 1 : 0;
    max_y = height > 0 ? height - 1 : 0;
    state.x = clamp(state.x, 0, max_x);
    state.y = clamp(state.y, 0, max_y);
    console_unlock(flags);
}

void mouse_warp(int32_t x, int32_t y) {
    uint64_t flags = console_lock();
    state.x = clamp(x, 0, max_x);
    state.y = clamp(y, 0, max_y);
    state.events++;
    console_unlock(flags);
}

void mouse_get(struct mouse_state *out) {
    uint64_t flags = console_lock();
    out->x = state.x;
    out->y = state.y;
    out->buttons = state.buttons;
    out->wheel = state.wheel;
    out->events = state.events;
    console_unlock(flags);
}

bool mouse_next_click(struct mouse_state *out) {
    uint64_t flags = console_lock();
    bool got = click_count > 0;
    if (got) {
        *out = clicks[click_head];
        click_head = (click_head + 1) % CLICK_QUEUE;
        click_count--;
    }
    console_unlock(flags);
    return got;
}

void mouse_clear_clicks(void) {
    uint64_t flags = console_lock();
    click_count = 0;
    console_unlock(flags);
}
