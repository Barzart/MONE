/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Ventanas de programas: lo que se dicen el kernel de MONE y la user32.dll
 * de MONE. Se pide con una llamada "unix" de Wine (syscall 0x7f00) con el
 * código en rdx y el argumento en r8. Este archivo lo usan los dos lados:
 * solo tipos de tamaño fijo. */
#ifndef MONE_MONEUI_H
#define MONE_MONEUI_H

#include <stdint.h>

#define MUI_CREATE     0x4d00 /* struct mui_window *: crea; devuelve id, x, y. */
#define MUI_DESTROY    0x4d01 /* id */
#define MUI_SET_TITLE  0x4d02 /* struct mui_window *: id, title, title_len. */
#define MUI_SHOW       0x4d03 /* id | (mostrar << 32) */
#define MUI_PRESENT    0x4d04 /* struct mui_present * */
#define MUI_GET_EVENT  0x4d05 /* struct mui_event *: 0, o 0x102 si no hubo. */
#define MUI_INFO       0x4d06 /* struct mui_window *: id 0 = la pantalla. */
#define MUI_SET_RECT   0x4d07 /* struct mui_window *: id, x, y, w, h (posición MUI_AUTO_POS = no moverla). */
#define MUI_CLIP_SET   0x4d08 /* struct mui_clip *: guarda texto en el portapapeles (data NULL: lo vacía). */
#define MUI_CLIP_GET   0x4d09 /* struct mui_clip *: copia el texto; bytes = lo que cabe / lo que mide. */
#define MUI_FIRST      MUI_CREATE
#define MUI_LAST       MUI_CLIP_GET

/* Portapapeles del sistema: texto UTF-16 (CF_UNICODETEXT), para todos los
 * programas. */
#define MUI_CLIP_MAX   (4u << 20)
struct mui_clip {
    uint64_t data;            /* Texto UTF-16, sin el 0 del final. */
    uint32_t bytes;
    uint32_t seq;             /* Sube cada vez que alguien lo cambia. */
};

#define MUI_MAX_TITLE  63     /* Letras (UTF-16) del título. */
#define MUI_AUTO_POS   (-32768)

/* Posición y tamaño son del área de adentro de la ventana (sin la barra de
 * título), en puntos de la pantalla. */
struct mui_window {
    uint32_t id;
    int32_t x, y, w, h;
    uint32_t title_len;
    uint64_t title;           /* UTF-16 */
    uint32_t flags;           /* MUI_FLAG_* (al crear); en MUI_INFO, si está agrandada. */
    uint32_t reserved;
};

#define MUI_FLAG_POPUP  1     /* Sin marco ni barra: menús y listas que se despliegan. */
#define MUI_FLAG_FIXED  2     /* Quien usa la PC no le puede cambiar el tamaño. */

/* Copia el rectángulo (x, y, w, h) de la imagen del programa a la ventana.
 * pixels apunta al punto (0, 0) del área de adentro; pitch en puntos. */
struct mui_present {
    uint32_t id;
    int32_t x, y, w, h;
    uint32_t pitch;
    uint64_t pixels;          /* 0x00RRGGBB */
};

#define MUI_EV_MOVE   1  /* x, y, buttons */
#define MUI_EV_DOWN   2  /* x, y, buttons; code = botón que cambió */
#define MUI_EV_UP     3
#define MUI_EV_CHAR   4  /* code = letra (Unicode) */
#define MUI_EV_KEY    5  /* Tecla apretada: code = VK_*, buttons = MUI_MOD_* */
#define MUI_EV_CLOSE  6  /* Clic en el botón rojo. */
#define MUI_EV_FOCUS  7
#define MUI_EV_BLUR   8
#define MUI_EV_SIZE   9  /* El área de adentro cambió: x, y = ancho y alto nuevos. */
#define MUI_EV_KEYUP  10 /* Tecla soltada: code = VK_*, buttons = MUI_MOD_* */

/* Teclas que se tienen apretadas (en MUI_EV_KEY y MUI_EV_KEYUP). */
#define MUI_MOD_SHIFT 1
#define MUI_MOD_CTRL  2
#define MUI_MOD_ALT   4  /* Opción (Alt izquierda). */
#define MUI_MOD_ALTGR 8
#define MUI_MOD_MONE  16 /* La tecla MONE (la de Windows). */

#define MUI_BUTTON_LEFT   1
#define MUI_BUTTON_RIGHT  2
#define MUI_BUTTON_MIDDLE 4

struct mui_event {
    uint32_t id;
    uint32_t type;
    int32_t x, y;             /* Relativos al área de adentro. */
    uint32_t buttons;
    uint32_t code;
    uint32_t timeout_ms;      /* Entrada: cuánto esperar como máximo. */
    uint32_t reserved;
};

#endif
