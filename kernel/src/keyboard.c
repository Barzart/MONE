/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "apic.h"
#include "cpu.h"
#include "interrupts.h"
#include "desktop.h"
#include "keyboard.h"

#define PS2_DATA    0x60
#define PS2_STATUS  0x64
#define PS2_COMMAND 0x64

#define BUFFER_SIZE 256
#define KEYS        0x59

/* Teclas muertas: no escriben nada hasta la tecla siguiente (´ + e = é). */
#define DEAD_ACUTE     "\x01"
#define DEAD_DIAERESIS "\x02"

struct layout {
    const char *name;
    const char *normal[KEYS];
    const char *shift[KEYS];
    const char *altgr[KEYS];
    /* Teclas a las que afecta Bloq Mayús (las letras). */
    bool letter[KEYS];
};

/* Códigos del juego 1 comunes a ambas distribuciones: letras, espacio, Intro... */
#define COMMON_NORMAL \
    [0x01] = "\x1b", [0x0e] = "\b", [0x0f] = "\t", [0x1c] = "\n", [0x39] = " ", \
    [0x10] = "q", [0x11] = "w", [0x12] = "e", [0x13] = "r", [0x14] = "t", \
    [0x15] = "y", [0x16] = "u", [0x17] = "i", [0x18] = "o", [0x19] = "p", \
    [0x1e] = "a", [0x1f] = "s", [0x20] = "d", [0x21] = "f", [0x22] = "g", \
    [0x23] = "h", [0x24] = "j", [0x25] = "k", [0x26] = "l", \
    [0x2c] = "z", [0x2d] = "x", [0x2e] = "c", [0x2f] = "v", [0x30] = "b", \
    [0x31] = "n", [0x32] = "m", [0x37] = "*", \
    [0x02] = "1", [0x03] = "2", [0x04] = "3", [0x05] = "4", [0x06] = "5", \
    [0x07] = "6", [0x08] = "7", [0x09] = "8", [0x0a] = "9", [0x0b] = "0"

#define COMMON_SHIFT \
    [0x01] = "\x1b", [0x0e] = "\b", [0x0f] = "\t", [0x1c] = "\n", [0x39] = " ", \
    [0x10] = "Q", [0x11] = "W", [0x12] = "E", [0x13] = "R", [0x14] = "T", \
    [0x15] = "Y", [0x16] = "U", [0x17] = "I", [0x18] = "O", [0x19] = "P", \
    [0x1e] = "A", [0x1f] = "S", [0x20] = "D", [0x21] = "F", [0x22] = "G", \
    [0x23] = "H", [0x24] = "J", [0x25] = "K", [0x26] = "L", \
    [0x2c] = "Z", [0x2d] = "X", [0x2e] = "C", [0x2f] = "V", [0x30] = "B", \
    [0x31] = "N", [0x32] = "M", [0x37] = "*"

#define COMMON_LETTERS \
    [0x10] = true, [0x11] = true, [0x12] = true, [0x13] = true, [0x14] = true, \
    [0x15] = true, [0x16] = true, [0x17] = true, [0x18] = true, [0x19] = true, \
    [0x1e] = true, [0x1f] = true, [0x20] = true, [0x21] = true, [0x22] = true, \
    [0x23] = true, [0x24] = true, [0x25] = true, [0x26] = true, \
    [0x2c] = true, [0x2d] = true, [0x2e] = true, [0x2f] = true, [0x30] = true, \
    [0x31] = true, [0x32] = true

static const struct layout latam = {
    .name = "espanol de Latinoamerica",
    .normal = {
        COMMON_NORMAL,
        [0x0c] = "'", [0x0d] = "¿", [0x1a] = DEAD_ACUTE, [0x1b] = "+",
        [0x27] = "ñ", [0x28] = "{", [0x29] = "|", [0x2b] = "}",
        [0x33] = ",", [0x34] = ".", [0x35] = "-", [0x56] = "<",
    },
    .shift = {
        COMMON_SHIFT,
        [0x02] = "!", [0x03] = "\"", [0x04] = "#", [0x05] = "$", [0x06] = "%",
        [0x07] = "&", [0x08] = "/", [0x09] = "(", [0x0a] = ")", [0x0b] = "=",
        [0x0c] = "?", [0x0d] = "¡", [0x1a] = DEAD_DIAERESIS, [0x1b] = "*",
        [0x27] = "Ñ", [0x28] = "[", [0x29] = "°", [0x2b] = "]",
        [0x33] = ";", [0x34] = ":", [0x35] = "_", [0x56] = ">",
    },
    .altgr = {
        [0x10] = "@", [0x0c] = "\\", [0x1b] = "~", [0x28] = "^", [0x2b] = "`",
        [0x29] = "¬",
    },
    .letter = { COMMON_LETTERS, [0x27] = true },
};

static const struct layout us = {
    .name = "ingles de EE. UU.",
    .normal = {
        COMMON_NORMAL,
        [0x0c] = "-", [0x0d] = "=", [0x1a] = "[", [0x1b] = "]",
        [0x27] = ";", [0x28] = "'", [0x29] = "`", [0x2b] = "\\",
        [0x33] = ",", [0x34] = ".", [0x35] = "/", [0x56] = "\\",
    },
    .shift = {
        COMMON_SHIFT,
        [0x02] = "!", [0x03] = "@", [0x04] = "#", [0x05] = "$", [0x06] = "%",
        [0x07] = "^", [0x08] = "&", [0x09] = "*", [0x0a] = "(", [0x0b] = ")",
        [0x0c] = "_", [0x0d] = "+", [0x1a] = "{", [0x1b] = "}",
        [0x27] = ":", [0x28] = "\"", [0x29] = "~", [0x2b] = "|",
        [0x33] = "<", [0x34] = ">", [0x35] = "?", [0x56] = "|",
    },
    .altgr = { 0 },
    .letter = { COMMON_LETTERS },
};

/* Vocales con tilde o diéresis, en el mismo orden que "aeiouAEIOU". */
static const char *const acute[10] = { "á", "é", "í", "ó", "ú", "Á", "É", "Í", "Ó", "Ú" };
static const char *const diaeresis[10] = { "ä", "ë", "ï", "ö", "ü", "Ä", "Ë", "Ï", "Ö", "Ü" };

static const struct layout *current = &latam;

static volatile char buffer[BUFFER_SIZE];
static volatile uint32_t head, tail;
static bool shift, caps_lock, altgr, extended, ctrl, alt, mone_key;

/* Teclas y texto para las ventanas de programas (solo con el escritorio). */
static volatile uint32_t events[BUFFER_SIZE];
static volatile uint32_t ev_head, ev_tail;

static void push_event(uint32_t e) {
    if (!desktop_active()) return;
    uint32_t next = (ev_head + 1) % BUFFER_SIZE;
    if (next == ev_tail) return;
    events[ev_head] = e;
    ev_head = next;
}

static uint32_t mods(void) {
    return (shift ? KEY_MOD_SHIFT : 0) | (ctrl ? KEY_MOD_CTRL : 0) | (alt ? KEY_MOD_ALT : 0)
         | (altgr ? KEY_MOD_ALTGR : 0) | (mone_key ? KEY_MOD_MONE : 0);
}

/* Código de tecla (VK_ de Windows) de cada código del juego 1. */
static const uint8_t vk_normal[0x59] = {
    [0x01] = 0x1b, [0x02] = '1', [0x03] = '2', [0x04] = '3', [0x05] = '4', [0x06] = '5', [0x07] = '6',
    [0x08] = '7', [0x09] = '8', [0x0a] = '9', [0x0b] = '0', [0x0c] = 0xbd, [0x0d] = 0xbb, [0x0e] = 0x08,
    [0x0f] = 0x09, [0x10] = 'Q', [0x11] = 'W', [0x12] = 'E', [0x13] = 'R', [0x14] = 'T', [0x15] = 'Y',
    [0x16] = 'U', [0x17] = 'I', [0x18] = 'O', [0x19] = 'P', [0x1a] = 0xdb, [0x1b] = 0xdd, [0x1c] = 0x0d,
    [0x1d] = 0x11, [0x1e] = 'A', [0x1f] = 'S', [0x20] = 'D', [0x21] = 'F', [0x22] = 'G', [0x23] = 'H',
    [0x24] = 'J', [0x25] = 'K', [0x26] = 'L', [0x27] = 0xba, [0x28] = 0xde, [0x29] = 0xc0, [0x2a] = 0x10,
    [0x2b] = 0xdc, [0x2c] = 'Z', [0x2d] = 'X', [0x2e] = 'C', [0x2f] = 'V', [0x30] = 'B', [0x31] = 'N',
    [0x32] = 'M', [0x33] = 0xbc, [0x34] = 0xbe, [0x35] = 0xbf, [0x36] = 0x10, [0x37] = 0x6a, [0x38] = 0x12,
    [0x39] = ' ', [0x3a] = 0x14, [0x3b] = 0x70, [0x3c] = 0x71, [0x3d] = 0x72, [0x3e] = 0x73, [0x3f] = 0x74,
    [0x40] = 0x75, [0x41] = 0x76, [0x42] = 0x77, [0x43] = 0x78, [0x44] = 0x79, [0x45] = 0x90, [0x46] = 0x91,
    [0x47] = 0x24, [0x48] = 0x26, [0x49] = 0x21, [0x4a] = 0x6d, [0x4b] = 0x25, [0x4c] = 0x0c, [0x4d] = 0x27,
    [0x4e] = 0x6b, [0x4f] = 0x23, [0x50] = 0x28, [0x51] = 0x22, [0x52] = 0x2d, [0x53] = 0x2e, [0x56] = 0xe2,
    [0x57] = 0x7a, [0x58] = 0x7b,
};

static uint8_t vk_extended(uint8_t key) {
    switch (key) {
    case 0x1c: return 0x0d;  /* Intro del teclado numérico. */
    case 0x1d: return 0x11;  /* Ctrl derecha. */
    case 0x35: return 0x6f;  /* / del teclado numérico. */
    case 0x38: return 0x12;  /* AltGr. */
    case 0x47: return 0x24;  /* Inicio. */
    case 0x48: return 0x26;  /* Flechas. */
    case 0x4b: return 0x25;
    case 0x4d: return 0x27;
    case 0x50: return 0x28;
    case 0x49: return 0x21;  /* Re Pág. */
    case 0x51: return 0x22;  /* Av Pág. */
    case 0x4f: return 0x23;  /* Fin. */
    case 0x52: return 0x2d;  /* Insertar. */
    case 0x53: return 0x2e;  /* Suprimir. */
    case 0x5b: return 0x5b;  /* Tecla MONE (la de Windows). */
    case 0x5c: return 0x5c;
    case 0x5d: return 0x5d;  /* Menú. */
    default: return 0;
    }
}
static char dead; /* 0, o el primer byte de DEAD_ACUTE / DEAD_DIAERESIS. */

static void push_text(const char *s) {
    for (const char *t = s; *t != '\0'; t++) push_event((uint8_t)*t);
    for (; *s != '\0'; s++) {
        uint32_t next = (head + 1) % BUFFER_SIZE;
        if (next == tail) {
            return;
        }
        buffer[head] = *s;
        head = next;
    }
}

static void type_text(const char *s) {
    if (s[0] == DEAD_ACUTE[0] || s[0] == DEAD_DIAERESIS[0]) {
        if (dead != 0) {
            /* Dos teclas muertas seguidas: escribir la primera tal cual. */
            push_text(dead == DEAD_ACUTE[0] ? "´" : "¨");
        }
        dead = s[0];
        return;
    }
    if (dead != 0) {
        const char *const *table = dead == DEAD_ACUTE[0] ? acute : diaeresis;
        const char *vowels = "aeiouAEIOU";
        char d = dead;
        dead = 0;
        if (s[1] == '\0') {
            for (int i = 0; i < 10; i++) {
                if (s[0] == vowels[i]) {
                    push_text(table[i]);
                    return;
                }
            }
        }
        push_text(d == DEAD_ACUTE[0] ? "´" : "¨");
        if (s[0] == ' ') {
            return; /* Tecla muerta + espacio = el acento solo. */
        }
    }
    push_text(s);
}

static void on_key(struct interrupt_frame *frame) {
    (void)frame;
    if ((inb(PS2_STATUS) & 0x21) != 0x01) {
        return; /* Nada, o un byte del mouse (lo lee su manejador). */
    }
    uint8_t code = inb(PS2_DATA);

    if (code == 0xe0) {
        extended = true;
        return;
    }
    bool ext = extended;
    extended = false;
    bool released = (code & 0x80) != 0;
    uint8_t key = code & 0x7f;

    /* Primero el estado de Ctrl, Alt y la tecla MONE, y la tecla para las
     * ventanas de programas (los 0x2a/0x36 extendidos son falsos). */
    if (key == 0x1d) ctrl = !released;
    if (key == 0x38 && !ext) alt = !released;
    if (ext && (key == 0x5b || key == 0x5c)) mone_key = !released;
    uint8_t vk = ext ? vk_extended(key) : key < sizeof(vk_normal) ? vk_normal[key] : 0;
    if (vk != 0 && !(ext && (key == 0x2a || key == 0x36))) {
        if (key == 0x2a || key == 0x36) shift = !released;
        if (ext && key == 0x38) altgr = !released;
        push_event(KEY_EVENT_KEY | (released ? 0 : KEY_EVENT_DOWN) | (mods() << 8) | vk);
    }

    if (ext) {
        if (key == 0x38) {
            altgr = !released; /* Alt derecha = AltGr. */
        } else if (key == 0x1c && !released) {
            type_text("\n"); /* Intro del teclado numérico. */
        } else if (key == 0x35 && !released) {
            type_text("/");
        }
        /* Flechas y demás teclas extendidas: más adelante. */
        return;
    }

    if (key == 0x2a || key == 0x36) {
        shift = !released;
        return;
    }
    if (released) {
        return;
    }
    if (key == 0x3a) {
        caps_lock = !caps_lock;
        return;
    }
    if (key >= KEYS) {
        return;
    }

    if (ctrl && !altgr) {
        return; /* Ctrl + tecla es un atajo, no texto. */
    }
    const char *text;
    if (altgr) {
        text = current->altgr[key];
    } else {
        bool upper = shift;
        if (caps_lock && current->letter[key]) {
            upper = !upper;
        }
        text = upper ? current->shift[key] : current->normal[key];
    }
    if (text != NULL) {
        type_text(text);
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

void keyboard_set_layout(enum keyboard_layout layout) {
    current = layout == KEYBOARD_LAYOUT_US ? &us : &latam;
}

const char *keyboard_layout_name(void) {
    return current->name;
}

char keyboard_read_char(void) {
    /* Con el escritorio, el teclado es de la consola solo si está al frente. */
    if (head == tail || !desktop_console_has_focus()) {
        return 0;
    }
    char c = buffer[tail];
    tail = (tail + 1) % BUFFER_SIZE;
    return c;
}

uint32_t keyboard_read_event(void) {
    if (ev_head == ev_tail) {
        return 0;
    }
    uint32_t e = events[ev_tail];
    ev_tail = (ev_tail + 1) % BUFFER_SIZE;
    return e;
}

char keyboard_read_raw(void) {
    if (head == tail) {
        return 0;
    }
    char c = buffer[tail];
    tail = (tail + 1) % BUFFER_SIZE;
    return c;
}
