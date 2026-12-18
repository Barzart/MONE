/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "mone.h"

void mone_print(const char *text) {
    size_t len = 0;
    while (text[len] != '\0') {
        len++;
    }
    mone_write(text, len);
}

void mone_print_number(int64_t value) {
    char buf[24];
    int pos = 23;
    buf[pos] = '\0';
    uint64_t v = value < 0 ? (uint64_t)(-(value + 1)) + 1 : (uint64_t)value;
    do {
        buf[--pos] = (char)('0' + v % 10);
        v /= 10;
    } while (v != 0);
    if (value < 0) {
        buf[--pos] = '-';
    }
    mone_print(&buf[pos]);
}

/* Punto de entrada de todos los programas. */
__attribute__((noreturn)) void _start(void) {
    mone_exit(main());
}
