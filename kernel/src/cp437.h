/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Unicode a la página de códigos 437, que es la de la letra de 8x16 puntos.
 * La usan el escritorio del kernel y la gdi32.dll de MONE. */
#ifndef MONE_CP437_H
#define MONE_CP437_H

#include <stddef.h>
#include <stdint.h>

/* Unicode a la página de códigos 437 de la letra: lo que usa el español. */
static inline uint8_t to_cp437(uint32_t cp) {
    if (cp < 0x80) return (uint8_t)cp;
    static const struct { uint16_t u; uint8_t c; } table[] = {
        { 0xe1, 0xa0 }, { 0xe9, 0x82 }, { 0xed, 0xa1 }, { 0xf3, 0xa2 }, { 0xfa, 0xa3 },
        { 0xf1, 0xa4 }, { 0xd1, 0xa5 }, { 0xfc, 0x81 }, { 0xdc, 0x9a }, { 0xc9, 0x90 },
        { 0xbf, 0xa8 }, { 0xa1, 0xad }, { 0xc1, 'A' }, { 0xcd, 'I' }, { 0xd3, 'O' },
        { 0xda, 'U' }, { 0xb0, 0xf8 }, { 0xe7, 0x87 }, { 0xc7, 0x80 }, { 0xe0, 0x85 },
        { 0xe8, 0x8a }, { 0xe2, 0x83 }, { 0xea, 0x88 }, { 0xf4, 0x93 }, { 0xe4, 0x84 },
        { 0xf6, 0x94 }, { 0xb7, 0xfa }, { 0x2022, 0x07 }, { 0xab, 0xae }, { 0xbb, 0xaf },
    };
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
        if (table[i].u == cp) return table[i].c;
    }
    return '?';
}

#endif
