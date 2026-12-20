/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Escritorio de MONE (etapa 7, parte 1). Todo se dibuja en una copia de la
 * pantalla en memoria y luego se copia de una vez, para que no parpadee.
 *
 * Un hilo del kernel atiende el mouse unas 60 veces por segundo: un clic en
 * una ventana la pone al frente; arrastrar la barra de título la mueve; los
 * botones de colores de la barra la cierran o la esconden, y la barra de
 * tareas de abajo la vuelve a mostrar. La consola de MONE vive en una
 * ventana con su propia terminal (flanterm) que dibuja en la memoria de la
 * ventana. */
#include <limine.h>
#include <flanterm.h>
#include <flanterm_backends/fb.h>
#include "acpi.h"
#include "console.h"
#include "desktop.h"
#include "gfx.h"
#include "heap.h"
#include "keyboard.h"
#include "moneui.h"
#include "mouse.h"
#include "nt.h"
#include "process.h"
#include "usercopy.h"
#include "utf8.h"
#include "pmm.h"
#include "rtc.h"
#include "sched.h"
#include "serial.h"
#include "timer.h"

void *memset(void *dest, int c, size_t n);
void *memcpy(void *dest, const void *src, size_t n);

#define TITLE_H    28
#define TOPBAR_H   30   /* Barra de arriba, pegada al borde. */
#define DOCK_H     80   /* Espacio del muelle de abajo (con su margen). */
#define DOCK_ICON  48
#define MAX_WINDOWS 16
#define FIXED_WINDOWS 3   /* Consola, "Acerca de" y "Bienvenida". */
#define APP_WINDOWS_PER_PROCESS 8
#define EVENT_QUEUE 64

enum window_kind { WIN_CONSOLE, WIN_ABOUT, WIN_WELCOME, WIN_APP };

struct window {
    enum window_kind kind;
    bool used;
    const char *title;
    struct rect r;          /* Marco completo, barra de título incluida. */
    struct surface content; /* Lo de adentro (la consola y los programas). */
    bool visible;
    /* Solo las ventanas de programas: */
    struct process *owner;
    uint32_t id;
    bool shown_once;        /* Ya se mostró una vez (ver MUI_SHOW). */
    uint32_t flags;         /* MUI_FLAG_* */
    bool maximized;
    struct rect saved;      /* Marco antes de agrandarla. */
    char title_buf[MUI_MAX_TITLE * 3 + 1];
    struct mui_event events[EVENT_QUEUE];
    unsigned ev_head, ev_count;
};

/* Colores del tema: claro, con acento azul. */
#define C_TITLE_FOCUS  RGB(0xe8, 0xec, 0xf2)
#define C_TITLE        RGB(0xf6, 0xf7, 0xf9)
#define C_BORDER_FOCUS RGB(0x4a, 0x7d, 0xd8)
#define C_BORDER       RGB(0xb8, 0xbe, 0xc8)
#define C_TEXT         RGB(0x1d, 0x23, 0x2b)
#define C_TEXT_DIM     RGB(0x6a, 0x72, 0x7d)
#define C_PANEL        RGB(0xff, 0xff, 0xff)
#define C_CLOSE        RGB(0xec, 0x5f, 0x57)
#define C_HIDE         RGB(0xf5, 0xbd, 0x4f)
#define C_ZOOM         RGB(0x5f, 0xc4, 0x5a)

static struct limine_framebuffer *screen_fb;
static struct surface back;           /* Copia de la pantalla en memoria. */
static struct surface wallpaper;
static struct window windows[MAX_WINDOWS];
static int order[MAX_WINDOWS];        /* Del fondo al frente. */
static int window_count;
static struct flanterm_context *console_term;
static volatile bool active, stopping, dirty;
static struct thread *thread;

/* Arrastre en curso: ventana y punto donde se agarró. */
static int drag = -1;
static int32_t drag_dx, drag_dy;
/* Cambio de tamaño en curso: ventana, punto de partida y marco que se ve. */
static int sizing = -1;
static int32_t sizing_x, sizing_y;
static struct rect sizing_frame;

#define MIN_CLIENT_W 120
#define MIN_CLIENT_H 40
static uint8_t last_buttons;
static int32_t cursor_x, cursor_y;

static void log_event(const char *what, const char *title) {
    /* Solo al puerto serie, para las pruebas: no ensucia la consola. */
    serial_write("[escritorio] ");
    serial_write(what);
    if (title != NULL) { serial_write(": "); serial_write(title); }
    serial_write("\r\n");
}

/* Candado de las ventanas: lo toman el hilo del escritorio y los programas
 * que piden algo. Quien espera cede el procesador (no gira con las
 * interrupciones apagadas), porque dibujar puede tardar. */
static struct thread *volatile lock_owner;

static void ui_lock(void) {
    struct thread *self = thread_current();
    for (;;) {
        uint64_t flags;
        __asm__ volatile ("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
        bool got = lock_owner == NULL;
        if (got) lock_owner = self;
        if (flags & 0x200) __asm__ volatile ("sti");
        if (got) return;
        thread_yield();
    }
}

static void ui_unlock(void) {
    lock_owner = NULL;
}

void desktop_set_framebuffer(struct limine_framebuffer *fb) {
    screen_fb = fb;
}

bool desktop_active(void) {
    return active;
}

static int top_window(void) {
    for (int i = window_count - 1; i >= 0; i--) {
        if (windows[order[i]].visible) return order[i];
    }
    return -1;
}

bool desktop_console_has_focus(void) {
    return !active || top_window() == 0;
}

void desktop_console_changed(void) {
    dirty = true;
}

/* --- Dibujo --- */

static bool is_popup(const struct window *w) {
    return w->kind == WIN_APP && (w->flags & MUI_FLAG_POPUP);
}

/* ¿Va al muelle? Las ventanas normales sí; las listas y menús que se
 * despliegan no, salvo que sean grandes (más de un cuarto de la pantalla):
 * así una ventana sin marco grande siempre se puede esconder, y un programa
 * no puede tapar el escritorio con una que no se quita. */
static bool in_dock(const struct window *w) {
    if (!is_popup(w)) return true;
    return (int64_t)w->r.w * w->r.h * 4 > (int64_t)back.w * back.h;
}

static bool resizable(const struct window *w) {
    return w->kind == WIN_APP && !(w->flags & (MUI_FLAG_POPUP | MUI_FLAG_FIXED));
}

static struct rect content_rect(const struct window *w) {
    if (is_popup(w)) return w->r;
    return (struct rect){ w->r.x + 1, w->r.y + TITLE_H, w->r.w - 2, w->r.h - TITLE_H - 1 };
}

static struct rect button_rect(const struct window *w, int i) {
    return (struct rect){ w->r.x + 12 + i * 20, w->r.y + 8, 12, 12 };
}

/* Esquina de abajo a la derecha: se arrastra para cambiar el tamaño. */
static struct rect grip_rect(const struct window *w) {
    return (struct rect){ w->r.x + w->r.w - 16, w->r.y + w->r.h - 16, 16, 16 };
}

static void draw_dot(struct surface *s, struct rect r, uint32_t color) {
    /* Círculo pequeño: un cuadrado con las esquinas recortadas. */
    gfx_fill(s, (struct rect){ r.x + 2, r.y, r.w - 4, r.h }, color);
    gfx_fill(s, (struct rect){ r.x, r.y + 2, r.w, r.h - 4 }, color);
    gfx_fill(s, (struct rect){ r.x + 1, r.y + 1, r.w - 2, r.h - 2 }, color);
}

static void line(struct surface *s, int32_t x, int32_t y, const char *text, uint32_t color, struct rect clip) {
    gfx_text(s, x, y, text, color, clip);
}

static void format_num(char *out, uint64_t v) {
    char tmp[24];
    int n = 0;
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v != 0 && n < 23);
    for (int i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
    out[n] = '\0';
}

static void append(char *dst, size_t size, const char *src) {
    size_t n = 0;
    while (dst[n] != '\0') n++;
    while (*src != '\0' && n + 1 < size) dst[n++] = *src++;
    dst[n] = '\0';
}

static void draw_about(struct surface *s, struct rect c) {
    gfx_fill(s, c, C_PANEL);
    int32_t x = c.x + 20, y = c.y + 18;
    int32_t mone_w = gfx_text_font(s, x, y, "MONE", C_BORDER_FOCUS, c, GFX_BOLD);
    line(s, x + mone_w + 10, y, "sistema operativo libre", C_TEXT_DIM, c);
    y += 30;
    char buf[80];
    buf[0] = '\0';
    append(buf, sizeof(buf), "Pantalla: ");
    char num[24];
    format_num(num, (uint64_t)back.w); append(buf, sizeof(buf), num);
    append(buf, sizeof(buf), " x ");
    format_num(num, (uint64_t)back.h); append(buf, sizeof(buf), num);
    line(s, x, y, buf, C_TEXT, c); y += 20;
    buf[0] = '\0';
    append(buf, sizeof(buf), "Memoria libre: ");
    format_num(num, pmm_free_pages() * 4 / 1024); append(buf, sizeof(buf), num);
    append(buf, sizeof(buf), " MiB de ");
    format_num(num, pmm_total_pages() * 4 / 1024); append(buf, sizeof(buf), num);
    append(buf, sizeof(buf), " MiB");
    line(s, x, y, buf, C_TEXT, c); y += 20;
    buf[0] = '\0';
    append(buf, sizeof(buf), "Procesadores: ");
    format_num(num, (uint64_t)acpi.cpu_count); append(buf, sizeof(buf), num);
    line(s, x, y, buf, C_TEXT, c); y += 20;
    line(s, x, y, mouse_present() ? "Mouse: PS/2" : "Mouse: no encontrado", C_TEXT, c); y += 30;
    line(s, x, y, "Licencia GPL-2.0 o posterior.", C_TEXT_DIM, c);
}

static void draw_welcome(struct surface *s, struct rect c) {
    gfx_fill(s, c, C_PANEL);
    int32_t x = c.x + 20, y = c.y + 16;
    static const char *const text[] = {
        "Bienvenido a MONE.",
        "",
        "- Arrastra una ventana por su barra de arriba.",
        "- Haz clic en una ventana para traerla al frente.",
        "- Rojo: cerrar. Amarillo: esconder.",
        "- El muelle de abajo vuelve a mostrar las ventanas.",
        "- En la consola, 'texto' vuelve a la pantalla de texto.",
    };
    for (size_t i = 0; i < sizeof(text) / sizeof(text[0]); i++) {
        line(s, x, y, text[i], i == 0 ? C_TEXT : C_TEXT_DIM, c);
        y += 20;
    }
}

static void draw_window(struct window *w, bool focused) {
    struct rect r = w->r;
    struct rect screen = { 0, 0, back.w, back.h };
    if (is_popup(w)) {
        gfx_blend(&back, (struct rect){ r.x + 2, r.y + 3, r.w, r.h }, 0, 40);
        struct rect visible;
        if (rect_intersect(r, screen, &visible)) gfx_blit(&back, r.x, r.y, &w->content, 0, 0, r.w, r.h, visible);
        gfx_frame(&back, (struct rect){ r.x - 1, r.y - 1, r.w + 2, r.h + 2 }, RGB(0x9c, 0xa6, 0xb6));
        return;
    }
    /* Sombra suave abajo, más marcada en la ventana del frente. */
    gfx_round_blend(&back, (struct rect){ r.x - 2, r.y + 2, r.w + 4, r.h + 8 }, 14, 0, focused ? 30 : 18);
    gfx_round_blend(&back, (struct rect){ r.x, r.y + 3, r.w, r.h + 3 }, 12, 0, focused ? 45 : 25);
    gfx_round_blend(&back, r, 10, focused ? RGB(0x9c, 0xa6, 0xb6) : C_BORDER, 255);
    gfx_round_gradient(&back, (struct rect){ r.x + 1, r.y + 1, r.w - 2, r.h - 2 }, 9,
                       focused ? C_TITLE : RGB(0xfb, 0xfb, 0xfc), focused ? C_TITLE_FOCUS : C_TITLE);
    static const uint32_t colors[3] = { C_CLOSE, C_HIDE, C_ZOOM };
    for (int i = 0; i < 3; i++) {
        draw_dot(&back, button_rect(w, i), focused ? colors[i] : RGB(0xcc, 0xcf, 0xd4));
    }
    int32_t tw = gfx_text_font_width(w->title, GFX_BOLD);
    struct rect title_clip = { r.x + 76, r.y, r.w - 86, TITLE_H };
    int32_t tx = r.x + (r.w - tw) / 2;
    if (tx < r.x + 76) tx = r.x + 76;
    gfx_text_font(&back, tx, r.y + 6, w->title, focused ? C_TEXT : C_TEXT_DIM, title_clip, GFX_BOLD);

    struct rect c = content_rect(w);
    struct rect visible;
    if (!rect_intersect(c, screen, &visible)) return;
    if (w->kind == WIN_CONSOLE) {
        uint64_t flags = console_lock(); /* Que la terminal no escriba a medias. */
        gfx_blit(&back, c.x, c.y, &w->content, 0, 0, c.w, c.h, visible);
        console_unlock(flags);
    } else if (w->kind == WIN_APP) {
        gfx_blit(&back, c.x, c.y, &w->content, 0, 0, c.w, c.h, visible);
        if (resizable(w) && !w->maximized) { /* Rayitas de la esquina para cambiar el tamaño. */
            struct rect g = grip_rect(w);
            for (int k = 0; k < 3; k++) {
                for (int d = 0; d <= 3 + k * 4; d++) {
                    gfx_fill(&back, (struct rect){ g.x + 12 - d, g.y + 12 - (3 + k * 4) + d, 1, 1 }, RGB(0x9c, 0xa6, 0xb6));
                }
            }
        }
    } else if (w->kind == WIN_ABOUT) {
        draw_about(&back, c);
    } else {
        draw_welcome(&back, c);
    }
}

/* El muelle: el botón M y un ícono por ventana, centrado abajo. */
static int dock_count(void) {
    int n = 0;
    for (int i = 0; i < MAX_WINDOWS; i++) if (windows[i].used && in_dock(&windows[i])) n++;
    return n;
}

static struct rect dock_rect(void) {
    int32_t n = 1 + dock_count(); /* Las listas que se despliegan no van al muelle. */
    int32_t w = 16 * 2 + n * DOCK_ICON + (n - 1) * 12 + 13;
    return (struct rect){ (back.w - w) / 2, back.h - DOCK_H + 8, w, DOCK_ICON + 16 };
}

/* slot 0 es el botón M; slot i + 1 es la ventana i. */
static struct rect dock_icon(int slot) {
    struct rect d = dock_rect();
    int32_t x = d.x + 16 + slot * (DOCK_ICON + 12) + (slot > 0 ? 13 : 0);
    return (struct rect){ x, d.y + 8, DOCK_ICON, DOCK_ICON };
}

/* La ventana del lugar slot del muelle (en el orden en que se abrieron). */
static int dock_window(int slot) {
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (windows[i].used && in_dock(&windows[i]) && slot-- == 0) return i;
    }
    return 0;
}

/* Texto centrado en r (a lo ancho y a lo alto). */
static void text_center(struct rect r, const char *text, uint32_t color, enum gfx_font font) {
    int32_t h = font == GFX_BIG ? 32 : 16;
    gfx_text_font(&back, r.x + (r.w - gfx_text_font_width(text, font)) / 2, r.y + (r.h - h) / 2, text, color, r, font);
}

static void draw_icon(struct rect r, int kind, const char *title) {
    struct rect clip = r;
    if (kind < 0) { /* Botón M: degradado de colores. */
        gfx_round_gradient(&back, r, 12, RGB(0xff, 0x7a, 0x59), RGB(0x5b, 0x6c, 0xff));
        text_center(clip, "M", RGB(0xff, 0xff, 0xff), GFX_BIG);
        return;
    }
    if (kind == WIN_CONSOLE) {
        gfx_round_blend(&back, r, 12, RGB(0x1b, 0x1f, 0x27), 255);
        text_center(clip, ">_", RGB(0x6e, 0xe7, 0xa8), GFX_BOLD);
    } else if (kind == WIN_ABOUT) {
        gfx_round_gradient(&back, r, 12, RGB(0x6f, 0xa8, 0xff), RGB(0x3a, 0x6f, 0xe0));
        text_center(clip, "i", RGB(0xff, 0xff, 0xff), GFX_BIG);
    } else if (kind == WIN_WELCOME) {
        gfx_round_gradient(&back, r, 12, RGB(0xff, 0xd8, 0x6b), RGB(0xff, 0xa8, 0x3a));
        text_center(clip, "Hola", RGB(0x5a, 0x33, 0x00), GFX_BOLD);
    } else { /* Programa: la primera letra de su título. */
        gfx_round_gradient(&back, r, 12, RGB(0xb4, 0x8c, 0xff), RGB(0x7a, 0x4c, 0xe0));
        char letter[2] = { '?', '\0' };
        for (const char *t = title; t != NULL && *t != '\0'; t++) {
            if ((*t >= 'a' && *t <= 'z') || (*t >= 'A' && *t <= 'Z') || (*t >= '0' && *t <= '9')) {
                letter[0] = *t;
                break;
            }
        }
        if (letter[0] >= 'a' && letter[0] <= 'z') letter[0] = (char)(letter[0] - 32);
        text_center(clip, letter, RGB(0xff, 0xff, 0xff), GFX_BIG);
    }
}

static void draw_dock(void) {
    struct rect d = dock_rect();
    gfx_round_blend(&back, (struct rect){ d.x, d.y + 3, d.w, d.h }, 22, 0, 40); /* Sombra. */
    gfx_round_blend(&back, d, 22, RGB(0xf4, 0xf6, 0xfb), 150);
    draw_icon(dock_icon(0), -1, NULL);
    struct rect sep = dock_icon(1);
    gfx_fill(&back, (struct rect){ sep.x - 13, d.y + 14, 1, d.h - 28 }, RGB(0x9a, 0xa3, 0xb3));
    for (int slot = 0; slot < dock_count(); slot++) {
        int i = dock_window(slot);
        struct rect r = dock_icon(slot + 1);
        draw_icon(r, windows[i].kind, windows[i].title);
        if (windows[i].visible) { /* Punto: la ventana está abierta. */
            gfx_round_blend(&back, (struct rect){ r.x + r.w / 2 - 2, r.y + r.h + 3, 5, 5 }, 2,
                            RGB(0x2a, 0x31, 0x3d), 255);
        }
    }
}

/* Día de la semana (0 = domingo), método de Sakamoto. */
static int weekday(int y, int m, int d) {
    static const int t[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) y--;
    return (y + y / 4 - y / 100 + y / 400 + t[(m - 1) % 12] + d) % 7;
}

static void draw_topbar(void) {
    struct rect bar = { 0, 0, back.w, TOPBAR_H };
    gfx_blend(&back, bar, RGB(0x1a, 0x1d, 0x2a), 170);
    uint32_t white = RGB(0xff, 0xff, 0xff), soft = RGB(0xdd, 0xe2, 0xec);
    /* Logo y nombre. */
    gfx_round_gradient(&back, (struct rect){ 12, 6, 18, 18 }, 5, RGB(0xff, 0x7a, 0x59), RGB(0x5b, 0x6c, 0xff));
    int32_t logo_w = gfx_text_font(&back, 38, 7, "M O N E", white, bar, GFX_BOLD);
    /* Escritorios (por ahora uno). */
    struct rect tab = { 38 + logo_w + 16, 4, gfx_text_width("Escritorio 1") + 24, 22 };
    gfx_round_blend(&back, tab, 8, white, 235);
    text_center(tab, "Escritorio 1", RGB(0x1d, 0x23, 0x2b), GFX_REGULAR);

    int32_t x = back.w - 12;
    struct rtc_time t;
    if (rtc_read(&t) && t.month >= 1 && t.month <= 12) {
        static const char *const days[7] = { "dom", "lun", "mar", "mié", "jue", "vie", "sáb" };
        static const char *const months[12] = { "ene", "feb", "mar", "abr", "may", "jun",
                                                "jul", "ago", "sep", "oct", "nov", "dic" };
        char clock[40] = "";
        char num[12];
        append(clock, sizeof(clock), days[weekday(t.year, t.month, t.day)]);
        append(clock, sizeof(clock), " ");
        format_num(num, t.day);
        append(clock, sizeof(clock), num);
        append(clock, sizeof(clock), " ");
        append(clock, sizeof(clock), months[t.month - 1]);
        append(clock, sizeof(clock), " · ");
        char hm[6] = "00:00";
        hm[0] = (char)('0' + t.hour / 10 % 10); hm[1] = (char)('0' + t.hour % 10);
        hm[3] = (char)('0' + t.minute / 10 % 10); hm[4] = (char)('0' + t.minute % 10);
        append(clock, sizeof(clock), hm);
        int32_t w = gfx_text_width(clock) + 20;
        x -= w;
        struct rect pill = { x, 4, w, 22 };
        gfx_round_blend(&back, pill, 8, white, 30);
        gfx_text(&back, x + 10, 7, clock, white, pill);
        x -= 8;
    }
    /* Idioma: español e inglés, los dos principales. */
    struct rect lang = { x - 64, 4, 64, 22 };
    gfx_round_blend(&back, lang, 8, white, 30);
    struct rect es = { lang.x + 4, 7, 26, 16 };
    gfx_round_blend(&back, es, 5, white, 255);
    text_center(es, "ES", RGB(0x1d, 0x23, 0x2b), GFX_BOLD);
    text_center((struct rect){ lang.x + 32, 7, 30, 16 }, "EN", soft, GFX_BOLD);
}

/* Flecha del puntero: '#' borde, '.' relleno. */
static const char *const cursor_shape[] = {
    "#", "##", "#.#", "#..#", "#...#", "#....#", "#.....#", "#......#", "#.......#",
    "#........#", "#.....#####", "#..#..#", "#.# #..#", "##  #..#", "#    #..#",
    "     #..#", "      ##",
};

static void draw_cursor(void) {
    for (int32_t y = 0; y < (int32_t)(sizeof(cursor_shape) / sizeof(cursor_shape[0])); y++) {
        for (int32_t x = 0; cursor_shape[y][x] != '\0'; x++) {
            char ch = cursor_shape[y][x];
            if (ch == ' ') continue;
            gfx_fill(&back, (struct rect){ cursor_x + x, cursor_y + y, 1, 1 },
                     ch == '#' ? RGB(0x10, 0x10, 0x10) : RGB(0xff, 0xff, 0xff));
        }
    }
}

static void present(void) {
    uint8_t *fb = screen_fb->address;
    for (int32_t y = 0; y < back.h; y++) {
        memcpy(fb + (size_t)y * screen_fb->pitch, back.px + (size_t)y * (size_t)back.pitch,
               (size_t)back.w * 4);
    }
}

static void compose(void) {
    gfx_blit(&back, 0, 0, &wallpaper, 0, 0, back.w, back.h, (struct rect){ 0, 0, back.w, back.h });
    int focus = top_window();
    for (int i = 0; i < window_count; i++) {
        struct window *w = &windows[order[i]];
        if (w->visible) draw_window(w, order[i] == focus);
    }
    if (sizing >= 0) { /* El marco nuevo, mientras se arrastra la esquina. */
        gfx_frame(&back, sizing_frame, RGB(0x2d, 0x5f, 0xb8));
        gfx_frame(&back, (struct rect){ sizing_frame.x + 1, sizing_frame.y + 1, sizing_frame.w - 2, sizing_frame.h - 2 },
                  RGB(0xff, 0xff, 0xff));
    }
    draw_topbar();
    draw_dock();
    draw_cursor();
    present();
}

static void glow(int32_t cx, int32_t cy, int32_t radius, uint32_t color, int32_t strength) {
    int64_t r2 = (int64_t)radius * radius;
    for (int32_t y = 0; y < wallpaper.h; y += 2) {
        for (int32_t x = 0; x < wallpaper.w; x += 2) {
            int64_t dx = x - cx, dy = y - cy;
            int64_t d2 = dx * dx + dy * dy;
            if (d2 >= r2) continue;
            int64_t f = r2 - d2; /* Se apaga suave hacia el borde. */
            uint8_t a = (uint8_t)(strength * (f * f / r2) / r2);
            gfx_blend(&wallpaper, (struct rect){ x, y, 2, 2 }, color, a);
        }
    }
}

static void make_wallpaper(void) {
    /* Azul de fondo, un brillo naranja arriba a la izquierda y uno verde
     * azulado abajo, como en el diseño del escritorio. */
    gfx_gradient(&wallpaper, (struct rect){ 0, 0, wallpaper.w, wallpaper.h },
                 RGB(0x3b, 0x5c, 0xc4), RGB(0x10, 0x3a, 0x66));
    int32_t w = wallpaper.w, h = wallpaper.h;
    glow(w / 6, h / 6, w * 3 / 5, RGB(0xff, 0x86, 0x58), 255);
    glow(w / 3, 0, w / 3, RGB(0xff, 0xb8, 0x6e), 120);
    glow(w * 5 / 9, h + h / 10, w / 2, RGB(0x1c, 0xc9, 0xa6), 220);
}

/* --- Ventanas --- */

/* --- Eventos para los programas --- */

static int capture = -1;      /* Ventana de programa que recibe el mouse. */
static uint8_t capture_buttons;

static void push_event(struct window *w, uint32_t type, int32_t x, int32_t y, uint32_t buttons, uint32_t code) {
    if (w->kind != WIN_APP) return;
    if (type == MUI_EV_MOVE && w->ev_count > 0) {
        /* Un movimiento seguido de otro: basta con el último. */
        struct mui_event *last = &w->events[(w->ev_head + w->ev_count - 1) % EVENT_QUEUE];
        if (last->type == MUI_EV_MOVE) {
            last->x = x;
            last->y = y;
            last->buttons = buttons;
            return;
        }
    }
    if (w->ev_count == EVENT_QUEUE) return; /* El programa no lee: se pierden. */
    struct mui_event *e = &w->events[(w->ev_head + w->ev_count) % EVENT_QUEUE];
    memset(e, 0, sizeof(*e));
    e->id = w->id;
    e->type = type;
    e->x = x;
    e->y = y;
    e->buttons = buttons;
    e->code = code;
    w->ev_count++;
}

static int top_window(void);

static void raise(int idx) {
    int before = top_window();
    int pos = -1;
    for (int i = 0; i < window_count; i++) if (order[i] == idx) pos = i;
    if (pos < 0) return;
    for (int i = pos; i < window_count - 1; i++) order[i] = order[i + 1];
    order[window_count - 1] = idx;
    windows[idx].visible = true;
    log_event("al frente", windows[idx].title);
    if (before != idx) {
        if (before >= 0) push_event(&windows[before], MUI_EV_BLUR, 0, 0, 0, 0);
        push_event(&windows[idx], MUI_EV_FOCUS, 0, 0, 0, 0);
    }
}

static int window_at(int32_t x, int32_t y) {
    for (int i = window_count - 1; i >= 0; i--) {
        struct window *w = &windows[order[i]];
        if (w->visible && rect_contains(w->r, x, y)) return order[i];
    }
    return -1;
}

static void keep_on_screen(struct window *w) {
    if (is_popup(w)) { /* Una lista se queda entera dentro de la pantalla si cabe. */
        if (w->r.x + w->r.w > back.w) w->r.x = back.w - w->r.w;
        if (w->r.y + w->r.h > back.h) w->r.y = back.h - w->r.h;
        if (w->r.x < 0) w->r.x = 0;
        if (w->r.y < TOPBAR_H) w->r.y = TOPBAR_H;
        return;
    }
    /* La barra de título siempre queda al alcance del mouse. */
    int32_t max_y = back.h - DOCK_H - TITLE_H;
    if (w->r.y < TOPBAR_H) w->r.y = TOPBAR_H;
    if (w->r.y > max_y) w->r.y = max_y;
    if (w->r.x > back.w - 80) w->r.x = back.w - 80;
    if (w->r.x + w->r.w < 80) w->r.x = 80 - w->r.w;
}

static void log_size(struct window *w) {
    char msg[MUI_MAX_TITLE * 3 + 32], num[16];
    msg[0] = '\0';
    append(msg, sizeof(msg), w->title);
    append(msg, sizeof(msg), " | ");
    struct rect c = content_rect(w);
    format_num(num, (uint64_t)c.w); append(msg, sizeof(msg), num);
    append(msg, sizeof(msg), "x");
    format_num(num, (uint64_t)c.h); append(msg, sizeof(msg), num);
    log_event("tamano", msg);
}

/* Cambia el área de adentro de una ventana de programa a cw x ch: lo que ya
 * estaba dibujado se conserva y el programa recibe MUI_EV_SIZE para volver
 * a pintar. false si no hay memoria (queda como estaba). */
static bool resize_window(struct window *w, int32_t cw, int32_t ch) {
    int32_t max_w = back.w - 2, max_h = back.h - TOPBAR_H - TITLE_H - 1;
    int32_t min_w = is_popup(w) ? 1 : MIN_CLIENT_W, min_h = is_popup(w) ? 1 : MIN_CLIENT_H;
    if (cw < min_w) cw = min_w;
    if (ch < min_h) ch = min_h;
    if (cw > max_w) cw = max_w;
    if (ch > max_h) ch = max_h;
    struct surface *old = &w->content;
    if (cw == old->w && ch == old->h) return true;
    uint32_t *px = kmalloc((size_t)cw * (size_t)ch * 4);
    if (px == NULL) return false;
    struct surface fresh = { px, cw, ch, cw };
    gfx_fill(&fresh, (struct rect){ 0, 0, cw, ch }, RGB(0xff, 0xff, 0xff));
    gfx_blit(&fresh, 0, 0, old, 0, 0, old->w, old->h, (struct rect){ 0, 0, cw, ch });
    kfree(old->px);
    w->content = fresh;
    if (is_popup(w)) {
        w->r.w = cw;
        w->r.h = ch;
    } else {
        w->r.w = cw + 2;
        w->r.h = ch + TITLE_H + 1;
    }
    push_event(w, MUI_EV_SIZE, cw, ch, 0, 0);
    log_size(w);
    dirty = true;
    return true;
}

/* Botón verde: agrandar al espacio libre del escritorio, o volver. */
static void toggle_maximize(struct window *w) {
    if (!resizable(w)) return;
    if (w->maximized) {
        struct rect s = w->saved;
        if (resize_window(w, s.w - 2, s.h - TITLE_H - 1)) {
            w->r.x = s.x;
            w->r.y = s.y;
            w->maximized = false;
        }
        return;
    }
    struct rect before = w->r;
    if (resize_window(w, back.w - 2, back.h - TOPBAR_H - DOCK_H - TITLE_H - 1)) {
        w->saved = before;
        w->r.x = 0;
        w->r.y = TOPBAR_H;
        w->maximized = true;
    }
}

static void on_press(int32_t x, int32_t y) {
    if (y < TOPBAR_H) return; /* La barra de arriba todavía no tiene menús. */
    if (rect_contains(dock_rect(), x, y)) {
        if (rect_contains(dock_icon(0), x, y)) { /* Botón M: "Acerca de". */
            raise(1);
            return;
        }
        for (int slot = 0; slot < dock_count(); slot++) {
            int i = dock_window(slot);
            if (rect_contains(dock_icon(slot + 1), x, y)) {
                if (windows[i].visible && top_window() == i) {
                    windows[i].visible = false;
                    if (capture == i) capture = -1;
                    log_event("escondida", windows[i].title);
                } else {
                    raise(i);
                }
                return;
            }
        }
        return;
    }
    int idx = window_at(x, y);
    if (idx < 0) return;
    struct window *w = &windows[idx];
    raise(idx);
    if (is_popup(w)) { /* Las listas no tienen marco: todo es adentro. */
        capture = idx;
        return;
    }
    if (resizable(w) && rect_contains(button_rect(w, 2), x, y)) {
        toggle_maximize(w);
        return;
    }
    if (resizable(w) && !w->maximized && rect_contains(grip_rect(w), x, y)) {
        sizing = idx;
        sizing_x = x;
        sizing_y = y;
        sizing_frame = w->r;
        return;
    }
    if (w->kind == WIN_APP && rect_contains(button_rect(w, 0), x, y)) {
        /* El programa decide si cierra (puede preguntar antes). */
        push_event(w, MUI_EV_CLOSE, 0, 0, 0, 0);
        log_event("pide cerrar", w->title);
        return;
    }
    if (w->kind == WIN_APP && rect_contains(content_rect(w), x, y)) {
        capture = idx;
        return;
    }
    if (rect_contains(button_rect(w, 0), x, y) || rect_contains(button_rect(w, 1), x, y)) {
        /* Cerrar o esconder: por ahora las dos la esconden; la barra la devuelve. */
        w->visible = false;
        log_event(rect_contains(button_rect(w, 0), x, y) ? "cerrada" : "escondida", w->title);
        return;
    }
    if (y < w->r.y + TITLE_H) {
        drag = idx;
        drag_dx = x - w->r.x;
        drag_dy = y - w->r.y;
    }
}

/* Mouse para las ventanas de programas: lo recibe la que tiene la
 * captura (se apretó un botón adentro) o, si no, la del frente cuando el
 * puntero está sobre su área. */
static void app_mouse(const struct mouse_state *m) {
    int target = capture;
    if (target < 0) {
        int top = top_window();
        if (top >= 0 && windows[top].kind == WIN_APP && window_at(m->x, m->y) == top
            && rect_contains(content_rect(&windows[top]), m->x, m->y)) {
            target = top;
        }
    }
    if (target < 0) return;
    struct window *w = &windows[target];
    struct rect c = content_rect(w);
    int32_t x = m->x - c.x, y = m->y - c.y;
    uint8_t changed = (uint8_t)((m->buttons ^ capture_buttons) & 7);
    if (capture < 0) changed = 0;
    push_event(w, MUI_EV_MOVE, x, y, m->buttons & 7, 0);
    for (uint8_t b = 1; b <= 4; b <<= 1) {
        if (!(changed & b)) continue;
        push_event(w, (m->buttons & b) ? MUI_EV_DOWN : MUI_EV_UP, x, y, m->buttons & 7, b);
    }
    capture_buttons = m->buttons & 7;
    if (capture >= 0 && capture_buttons == 0) capture = -1;
}

static void apply_mouse(const struct mouse_state *m) {
    cursor_x = m->x;
    cursor_y = m->y;
    bool left = m->buttons & MOUSE_LEFT, was_left = last_buttons & MOUSE_LEFT;
    bool any = (m->buttons & 7) != 0, was_any = (last_buttons & 7) != 0;
    if (any && !was_any) {
        if (left) {
            on_press(m->x, m->y);
        } else { /* Botón derecho o del medio: solo para los programas. */
            int idx = window_at(m->x, m->y);
            if (idx >= 0 && windows[idx].kind == WIN_APP && rect_contains(content_rect(&windows[idx]), m->x, m->y)) {
                raise(idx);
                capture = idx;
            }
        }
        if (capture >= 0) {
            capture_buttons = 0; /* Así el clic que capturó llega como "apretado". */
        }
    }
    if (capture >= 0 || (drag < 0 && sizing < 0)) app_mouse(m);
    if (sizing >= 0) {
        struct window *w = &windows[sizing];
        sizing_frame.w = w->r.w + (m->x - sizing_x);
        sizing_frame.h = w->r.h + (m->y - sizing_y);
        if (sizing_frame.w < MIN_CLIENT_W + 2) sizing_frame.w = MIN_CLIENT_W + 2;
        if (sizing_frame.h < MIN_CLIENT_H + TITLE_H + 1) sizing_frame.h = MIN_CLIENT_H + TITLE_H + 1;
        if (!left) {
            resize_window(w, sizing_frame.w - 2, sizing_frame.h - TITLE_H - 1);
            sizing = -1;
        }
    }
    if (left && drag >= 0) {
        windows[drag].r.x = m->x - drag_dx;
        windows[drag].r.y = m->y - drag_dy;
        keep_on_screen(&windows[drag]);
    }
    if (!left && was_left && drag >= 0) {
        log_event("movida", windows[drag].title);
        drag = -1;
    }
    last_buttons = m->buttons;
    dirty = true;
}

static void handle_mouse(void) {
    static uint32_t last_events;
    struct mouse_state m;
    /* Primero los clics que pasaron desde la última vuelta, en orden. */
    while (mouse_next_click(&m)) apply_mouse(&m);
    mouse_get(&m);
    if (m.events == last_events) return;
    last_events = m.events;
    apply_mouse(&m);
}

/* El teclado, para la ventana de programa que está al frente: las teclas
 * (apretar y soltar, con su código VK_) y el texto (UTF-8 a Unicode). */
static void handle_keys(void) {
    static uint32_t cp, need;
    int top = top_window();
    bool app = top >= 0 && windows[top].kind == WIN_APP;
    uint32_t e;
    if (app) {
        while (keyboard_read_raw() != 0) {} /* El texto de la consola no es para el programa. */
    }
    while ((e = keyboard_read_event()) != 0) {
        if (!app) continue;
        struct window *w = &windows[top];
        if (e & KEY_EVENT_KEY) {
            push_event(w, (e & KEY_EVENT_DOWN) ? MUI_EV_KEY : MUI_EV_KEYUP, 0, 0, (e >> 8) & 0xff, e & 0xff);
            continue;
        }
        uint8_t b = (uint8_t)e;
        if (need > 0 && (b & 0xc0) == 0x80) {
            cp = (cp << 6) | (b & 0x3f);
            if (--need == 0) push_event(w, MUI_EV_CHAR, 0, 0, 0, cp);
            continue;
        }
        need = 0;
        if (b >= 0xf0) { cp = b & 0x07; need = 3; continue; }
        if (b >= 0xe0) { cp = b & 0x0f; need = 2; continue; }
        if (b >= 0xc0) { cp = b & 0x1f; need = 1; continue; }
        if (b >= 0x80) continue;
        if (b == '\n') b = '\r';
        if (b == 0x7f) b = '\b';
        push_event(w, MUI_EV_CHAR, 0, 0, 0, b);
    }
    if (!app) need = 0;
}

static void desktop_thread(void *arg) {
    (void)arg;
    uint64_t last_clock = 0;
    while (!stopping) {
        ui_lock();
        handle_mouse();
        handle_keys();
        uint64_t now = timer_ticks();
        if (now - last_clock >= TIMER_HZ) { /* El reloj, una vez por segundo. */
            last_clock = now;
            dirty = true;
        }
        if (dirty) {
            dirty = false;
            compose();
        }
        ui_unlock();
        thread_sleep_ms(16);
    }
    active = false;
    stopping = false;
    thread_exit();
}

/* --- Ventanas de programas (llamadas MUI_*) --- */

static struct window *app_window(struct process *p, uint32_t id) {
    uint32_t slot = id & 0xff;
    if (slot < FIXED_WINDOWS || slot >= MAX_WINDOWS) return NULL;
    struct window *w = &windows[slot];
    if (!w->used || w->kind != WIN_APP || w->owner != p || w->id != id) return NULL;
    return w;
}

static bool read_title(struct window *w, uint64_t title, uint32_t len) {
    uint16_t buf[MUI_MAX_TITLE];
    if (len > MUI_MAX_TITLE) len = MUI_MAX_TITLE;
    if (len > 0 && !copy_from_user(buf, title, len * 2)) return false;
    for (uint32_t i = 0; i < len; i++) {
        if (buf[i] < 0x20 || buf[i] == 0x7f) buf[i] = ' '; /* Sin saltos de línea ni controles. */
    }
    utf16_to_utf8(buf, len, w->title_buf, sizeof(w->title_buf));
    if (w->title_buf[0] == '\0') append(w->title_buf, sizeof(w->title_buf), "Programa");
    w->title = w->title_buf;
    return true;
}

static void remove_window(int idx) {
    struct window *w = &windows[idx];
    int pos = -1;
    for (int i = 0; i < window_count; i++) if (order[i] == idx) pos = i;
    if (pos >= 0) {
        for (int i = pos; i < window_count - 1; i++) order[i] = order[i + 1];
        window_count--;
    }
    if (capture == idx) capture = -1;
    if (drag == idx) drag = -1;
    if (sizing == idx) sizing = -1;
    log_event("ventana cerrada", w->title);
    kfree(w->content.px);
    uint32_t id = w->id;
    memset(w, 0, sizeof(*w));
    w->id = id; /* Para que el siguiente id de este lugar sea otro. */
    /* La que queda al frente se entera (por ejemplo, al cerrar un menú). */
    int top = top_window();
    if (pos == window_count && top >= 0) push_event(&windows[top], MUI_EV_FOCUS, 0, 0, 0, 0);
    dirty = true;
}

static ntstatus ui_create(struct process *p, uint64_t args) {
    struct mui_window req;
    if (!copy_from_user(&req, args, sizeof(req))) return STATUS_ACCESS_VIOLATION;
    int32_t max_w = back.w - 2, max_h = back.h - TOPBAR_H - TITLE_H - 1;
    if (req.w < 1 || req.h < 1) return STATUS_INVALID_PARAMETER;
    if (req.w > max_w) req.w = max_w;
    if (req.h > max_h) req.h = max_h;
    int mine = 0, slot = -1;
    for (int i = FIXED_WINDOWS; i < MAX_WINDOWS; i++) {
        if (windows[i].used && windows[i].owner == p) mine++;
        if (!windows[i].used && slot < 0) slot = i;
    }
    if (mine >= APP_WINDOWS_PER_PROCESS || slot < 0) return STATUS_NO_MEMORY;
    struct window *w = &windows[slot];
    uint32_t gen = ((w->id >> 8) + 1) & 0xffffff;
    if (gen == 0) gen = 1;
    struct surface content;
    content.px = kmalloc((size_t)req.w * (size_t)req.h * 4);
    if (content.px == NULL) return STATUS_NO_MEMORY;
    content.w = req.w;
    content.h = req.h;
    content.pitch = req.w;
    gfx_fill(&content, (struct rect){ 0, 0, req.w, req.h }, RGB(0xff, 0xff, 0xff));
    memset(w, 0, sizeof(*w));
    w->kind = WIN_APP;
    w->owner = p;
    w->id = (gen << 8) | (uint32_t)slot;
    w->content = content;
    w->flags = req.flags & (MUI_FLAG_POPUP | MUI_FLAG_FIXED);
    if (!read_title(w, req.title, req.title_len)) {
        kfree(content.px);
        memset(w, 0, sizeof(*w));
        return STATUS_ACCESS_VIOLATION;
    }
    int32_t x = req.x, y = req.y;
    if (x != MUI_AUTO_POS && y != MUI_AUTO_POS) { /* Que nada se desborde: keep_on_screen hace el resto. */
        if (x < -16384) x = -16384;
        if (x > 16384) x = 16384;
        if (y < -16384) y = -16384;
        if (y > 16384) y = 16384;
    }
    if (x == MUI_AUTO_POS || y == MUI_AUTO_POS) { /* En cascada. */
        int n = slot - FIXED_WINDOWS;
        x = back.w / 2 - req.w / 2 + n * 28 - 60;
        y = TOPBAR_H + 60 + TITLE_H + n * 28;
    }
    if (is_popup(w)) {
        if (x == MUI_AUTO_POS || y == MUI_AUTO_POS) { x = back.w / 2; y = back.h / 2; }
        w->r = (struct rect){ x, y, req.w, req.h };
    } else {
        w->r = (struct rect){ x - 1, y - TITLE_H, req.w + 2, req.h + TITLE_H + 1 };
    }
    keep_on_screen(w);
    w->used = true;
    w->visible = false; /* Se ve con ShowWindow (MUI_SHOW). */
    order[window_count++] = slot;
    struct rect c = content_rect(w);
    req.id = w->id;
    req.x = c.x;
    req.y = c.y;
    req.w = c.w;
    req.h = c.h;
    char msg[MUI_MAX_TITLE * 3 + 64], num[16];
    msg[0] = '\0';
    append(msg, sizeof(msg), w->title);
    append(msg, sizeof(msg), " | cliente ");
    format_num(num, (uint64_t)c.x); append(msg, sizeof(msg), num);
    append(msg, sizeof(msg), ",");
    format_num(num, (uint64_t)c.y); append(msg, sizeof(msg), num);
    append(msg, sizeof(msg), " ");
    format_num(num, (uint64_t)c.w); append(msg, sizeof(msg), num);
    append(msg, sizeof(msg), "x");
    format_num(num, (uint64_t)c.h); append(msg, sizeof(msg), num);
    log_event("ventana nueva", msg);
    dirty = true;
    if (!copy_to_user(args, &req, sizeof(req))) {
        remove_window(slot);
        return STATUS_ACCESS_VIOLATION;
    }
    return STATUS_SUCCESS;
}

static ntstatus ui_present(struct process *p, uint64_t args) {
    struct mui_present req;
    if (!copy_from_user(&req, args, sizeof(req))) return STATUS_ACCESS_VIOLATION;
    struct window *w = app_window(p, req.id);
    if (w == NULL) return STATUS_INVALID_HANDLE;
    struct surface *c = &w->content;
    /* Recortar a la ventana; todo en 64 bits para que nada se desborde. */
    int64_t x0 = req.x < 0 ? 0 : req.x, y0 = req.y < 0 ? 0 : req.y;
    int64_t x1 = (int64_t)req.x + req.w, y1 = (int64_t)req.y + req.h;
    if (x1 > c->w) x1 = c->w;
    if (y1 > c->h) y1 = c->h;
    if (x0 >= x1 || y0 >= y1) return STATUS_SUCCESS;
    if (req.pitch < (uint32_t)c->w || req.pitch > 65536) return STATUS_INVALID_PARAMETER;
    for (int64_t y = y0; y < y1; y++) {
        uint64_t src = req.pixels + ((uint64_t)y * req.pitch + (uint64_t)x0) * 4;
        if (!copy_from_user(c->px + (size_t)y * (size_t)c->pitch + (size_t)x0, src, (size_t)(x1 - x0) * 4)) {
            return STATUS_ACCESS_VIOLATION;
        }
    }
    if (w->visible) dirty = true;
    return STATUS_SUCCESS;
}

static bool pop_event(struct process *p, struct mui_event *out) {
    for (int i = FIXED_WINDOWS; i < MAX_WINDOWS; i++) {
        struct window *w = &windows[i];
        if (!w->used || w->owner != p || w->ev_count == 0) continue;
        *out = w->events[w->ev_head];
        w->ev_head = (w->ev_head + 1) % EVENT_QUEUE;
        w->ev_count--;
        return true;
    }
    return false;
}

/* Portapapeles: texto de cualquier programa, para cualquier programa (como
 * en Windows). Lo protege ui_lock; la copia desde el programa se hace antes.
 * Una app aislada solo lo lee si su ventana está al frente (cuando la
 * persona pega en ella), así no puede espiar lo que se copia en otras. */
static uint16_t *clip_text;
static uint32_t clip_bytes, clip_seq;

static int64_t clip_call(uint32_t code, uint64_t args) {
    struct mui_clip req;
    if (!copy_from_user(&req, args, sizeof(req))) return STATUS_ACCESS_VIOLATION;
    if (code == MUI_CLIP_SET) {
        uint16_t *copy = NULL;
        uint32_t bytes = req.data != 0 ? req.bytes & ~1u : 0;
        if (bytes > MUI_CLIP_MAX) return STATUS_INVALID_PARAMETER;
        if (bytes > 0) {
            copy = kmalloc(bytes);
            if (copy == NULL) return STATUS_NO_MEMORY;
            if (!copy_from_user(copy, req.data, bytes)) {
                kfree(copy);
                return STATUS_ACCESS_VIOLATION;
            }
        }
        ui_lock();
        uint16_t *old = clip_text;
        clip_text = copy;
        clip_bytes = bytes;
        clip_seq++;
        ui_unlock();
        kfree(old);
        return STATUS_SUCCESS;
    }
    /* MUI_CLIP_GET: se copia bajo el candado para no leer un texto ya borrado. */
    int64_t st = STATUS_SUCCESS;
    ui_lock();
    uint32_t cap = req.bytes;
    struct process *p = process_current();
    int front = top_window();
    bool allowed = !p->isolated || (active && front >= 0 && windows[front].kind == WIN_APP
                                    && windows[front].owner == p);
    req.bytes = allowed ? clip_bytes : 0;
    req.seq = clip_seq;
    if (allowed && req.data != 0 && clip_bytes > 0) {
        if (cap < clip_bytes) st = STATUS_BUFFER_TOO_SMALL;
        else if (!copy_to_user(req.data, clip_text, clip_bytes)) st = STATUS_ACCESS_VIOLATION;
    }
    ui_unlock();
    if (st != STATUS_ACCESS_VIOLATION && !copy_to_user(args, &req, sizeof(req))) st = STATUS_ACCESS_VIOLATION;
    return st;
}

int64_t desktop_ui_call(uint32_t code, uint64_t args) {
    struct process *p = process_current();
    if (p == NULL) return STATUS_INVALID_PARAMETER;
    if (code == MUI_CLIP_SET || code == MUI_CLIP_GET) return clip_call(code, args);
    if (code == MUI_CREATE && !active) {
        /* El primer programa con ventana abre el escritorio. */
        if (!desktop_start()) return STATUS_NOT_SUPPORTED;
    }
    if (back.px == NULL) return STATUS_NOT_SUPPORTED;
    if (code == MUI_GET_EVENT) {
        uint32_t timeout;
        if (!get_user32(args + __builtin_offsetof(struct mui_event, timeout_ms), &timeout)) {
            return STATUS_ACCESS_VIOLATION;
        }
        /* Se espera de a poco y nunca más de 100 ms seguidos: así el hilo
         * vuelve pronto a su programa (y se puede terminar). */
        if (timeout > 100) timeout = 100;
        uint64_t until = timer_ticks() + (timeout * TIMER_HZ + 999) / 1000;
        for (;;) {
            struct mui_event e;
            ui_lock();
            bool got = pop_event(p, &e);
            ui_unlock();
            if (got) return copy_to_user(args, &e, sizeof(e)) ? STATUS_SUCCESS : STATUS_ACCESS_VIOLATION;
            if (timer_ticks() >= until) return STATUS_TIMEOUT;
            thread_sleep_ms(10);
        }
    }
    ntstatus st;
    ui_lock();
    switch (code) {
    case MUI_CREATE:
        st = ui_create(p, args);
        break;
    case MUI_DESTROY: {
        struct window *w = app_window(p, (uint32_t)args);
        if (w == NULL) { st = STATUS_INVALID_HANDLE; break; }
        remove_window((int)(w - windows));
        st = STATUS_SUCCESS;
        break;
    }
    case MUI_SET_TITLE: {
        struct mui_window req;
        struct window *w;
        if (!copy_from_user(&req, args, sizeof(req))) { st = STATUS_ACCESS_VIOLATION; break; }
        if ((w = app_window(p, req.id)) == NULL) { st = STATUS_INVALID_HANDLE; break; }
        st = read_title(w, req.title, req.title_len) ? STATUS_SUCCESS : STATUS_ACCESS_VIOLATION;
        if (st == STATUS_SUCCESS) log_event("titulo", w->title);
        dirty = true;
        break;
    }
    case MUI_SHOW: {
        struct window *w = app_window(p, (uint32_t)args);
        if (w == NULL) { st = STATUS_INVALID_HANDLE; break; }
        int idx = (int)(w - windows);
        if (args >> 32) {
            /* Un programa no puede quitarle el frente (y el teclado) a otra
             * ventana: solo se pone al frente la primera vez que se muestra
             * o si ya tenía el frente. Si no, se ve detrás; quien usa la PC
             * la trae con un clic o desde el muelle. */
            if (!w->shown_once || top_window() == idx) {
                w->shown_once = true;
                raise(idx);
            } else {
                w->visible = true;
            }
        } else {
            w->visible = false;
            if (capture == idx) capture = -1;
        }
        dirty = true;
        st = STATUS_SUCCESS;
        break;
    }
    case MUI_PRESENT:
        st = ui_present(p, args);
        break;
    case MUI_INFO: {
        struct mui_window req;
        if (!copy_from_user(&req, args, sizeof(req))) { st = STATUS_ACCESS_VIOLATION; break; }
        if (req.id == 0) {
            req.x = 0;
            req.y = TOPBAR_H;
            req.w = back.w;
            req.h = back.h - TOPBAR_H - DOCK_H;
        } else {
            struct window *w = app_window(p, req.id);
            if (w == NULL) { st = STATUS_INVALID_HANDLE; break; }
            struct rect c = content_rect(w);
            req.x = c.x; req.y = c.y; req.w = c.w; req.h = c.h;
            req.flags = w->maximized ? 1 : 0;
        }
        st = copy_to_user(args, &req, sizeof(req)) ? STATUS_SUCCESS : STATUS_ACCESS_VIOLATION;
        break;
    }
    case MUI_SET_RECT: {
        struct mui_window req;
        struct window *w;
        if (!copy_from_user(&req, args, sizeof(req))) { st = STATUS_ACCESS_VIOLATION; break; }
        if ((w = app_window(p, req.id)) == NULL) { st = STATUS_INVALID_HANDLE; break; }
        st = STATUS_SUCCESS;
        if (req.w > 0 && req.h > 0 && !resize_window(w, req.w, req.h)) st = STATUS_NO_MEMORY;
        if (req.x != MUI_AUTO_POS && req.y != MUI_AUTO_POS) {
            int32_t x = req.x < -16384 ? -16384 : req.x > 16384 ? 16384 : req.x;
            int32_t y = req.y < -16384 ? -16384 : req.y > 16384 ? 16384 : req.y;
            if (is_popup(w)) { w->r.x = x; w->r.y = y; }
            else { w->r.x = x - 1; w->r.y = y - TITLE_H; }
            keep_on_screen(w);
        }
        w->maximized = false;
        dirty = true;
        break;
    }
    default:
        st = STATUS_NOT_SUPPORTED;
        break;
    }
    ui_unlock();
    return st;
}

void desktop_process_gone(struct process *p) {
    if (back.px == NULL) return;
    ui_lock();
    for (int i = FIXED_WINDOWS; i < MAX_WINDOWS; i++) {
        if (windows[i].used && windows[i].owner == p) remove_window(i);
    }
    ui_unlock();
}

/* --- Abrir y cerrar --- */

static void *term_alloc(size_t size) { return kmalloc(size); }
static void term_free(void *p, size_t size) { (void)size; kfree(p); }

static bool alloc_surface(struct surface *s, int32_t w, int32_t h) {
    s->px = kmalloc((size_t)w * (size_t)h * 4);
    if (s->px == NULL) return false;
    s->w = w;
    s->h = h;
    s->pitch = w;
    return true;
}

static bool setup(void) {
    if (back.px != NULL) return true; /* Ya se preparó una vez. */
    int32_t sw = (int32_t)screen_fb->width, sh = (int32_t)screen_fb->height;
    if (!alloc_surface(&back, sw, sh) || !alloc_surface(&wallpaper, sw, sh)) return false;
    make_wallpaper();

    /* Consola: 80 x 25 letras si caben. */
    int32_t cols = 80, rows = 25;
    while (cols * FONT_W + 12 > sw - 40 && cols > 40) cols--;
    while (rows * FONT_H + 12 + TITLE_H > sh - DOCK_H - TOPBAR_H - 30 && rows > 10) rows--;
    int32_t cw = cols * FONT_W + 12, ch = rows * FONT_H + 12;
    struct window *con = &windows[0];
    con->kind = WIN_CONSOLE;
    con->title = "Consola de MONE";
    con->r = (struct rect){ 40, TOPBAR_H + 20, cw + 2, ch + TITLE_H + 1 };
    if (!alloc_surface(&con->content, cw, ch)) return false;
    static const uint32_t bg = 0x101418, fg = 0xd8dee9;
    console_term = flanterm_fb_init(term_alloc, term_free, con->content.px,
                                    (size_t)cw, (size_t)ch, (size_t)cw * 4,
                                    8, 16, 8, 8, 8, 0, NULL, NULL, NULL, &bg, &fg, NULL, NULL,
                                    NULL, 0, 0, 1, 1, 1, 6, FLANTERM_FB_ROTATE_0, true);
    if (console_term == NULL) return false;

    struct window *about = &windows[1];
    about->kind = WIN_ABOUT;
    about->title = "Acerca de MONE";
    about->r = (struct rect){ sw - 420 > 60 ? sw - 420 : 60, 70, 380, 230 };

    struct window *hi = &windows[2];
    hi->kind = WIN_WELCOME;
    hi->title = "Bienvenida";
    hi->r = (struct rect){ sw / 2 - 230, sh / 2 + 10, 500, 190 };
    window_count = FIXED_WINDOWS;
    for (int i = 0; i < FIXED_WINDOWS; i++) {
        windows[i].used = true;
        order[i] = i;
        keep_on_screen(&windows[i]);
    }
    return true;
}

bool desktop_start(void) {
    if (active) {
        kprintf("El escritorio ya esta abierto.\n");
        return false;
    }
    if (screen_fb == NULL || screen_fb->bpp != 32 || screen_fb->memory_model != LIMINE_FRAMEBUFFER_RGB
        || screen_fb->red_mask_shift != 16 || screen_fb->green_mask_shift != 8 || screen_fb->blue_mask_shift != 0) {
        kprintf("No hay una pantalla grafica compatible (32 bits, RGB).\n");
        return false;
    }
    if (screen_fb->width < 640 || screen_fb->height < 480 || screen_fb->width > 8192 || screen_fb->height > 8192
        || screen_fb->pitch < screen_fb->width * 4) {
        kprintf("La pantalla debe medir entre 640x480 y 8192x8192.\n");
        return false;
    }
    if (!setup()) {
        kprintf("No hay memoria para el escritorio.\n");
        return false;
    }
    ui_lock();
    /* Las ventanas fijas vuelven a verse; las de programas siguen como
     * estaban. La consola, al frente. */
    for (int i = 0; i < FIXED_WINDOWS; i++) windows[i].visible = true;
    int pos = 0;
    for (int i = 1; i < MAX_WINDOWS; i++) {
        if (windows[i].used) order[pos++] = i;
    }
    order[pos++] = 0;
    window_count = pos;
    capture = -1;
    ui_unlock();
    mouse_set_bounds(back.w, back.h);
    mouse_warp(back.w / 2, back.h / 2);
    struct mouse_state m;
    mouse_clear_clicks();
    mouse_get(&m);
    cursor_x = m.x;
    cursor_y = m.y;
    drag = -1;
    last_buttons = m.buttons;
    stopping = false;
    active = true;
    dirty = true;
    console_set_redirect(console_term);
    thread = thread_create("escritorio", desktop_thread, NULL, NULL);
    if (thread == NULL) {
        console_set_redirect(NULL);
        active = false;
        kprintf("No se pudo abrir el escritorio.\n");
        return false;
    }
    char size[24];
    format_num(size, (uint64_t)back.w);
    append(size, sizeof(size), "x");
    char num[12];
    format_num(num, (uint64_t)back.h);
    append(size, sizeof(size), num);
    log_event("abierto", size); /* Las pruebas calculan dónde hacer clic con esto. */
    return true;
}

void desktop_stop(void) {
    if (!active) return;
    stopping = true;
    while (active) thread_sleep_ms(10);
    console_set_redirect(NULL);
    log_event("cerrado", NULL);
}
