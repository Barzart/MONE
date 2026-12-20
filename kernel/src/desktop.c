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
#include "mouse.h"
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
#define MAX_WINDOWS 4

enum window_kind { WIN_CONSOLE, WIN_ABOUT, WIN_WELCOME };

struct window {
    enum window_kind kind;
    const char *title;
    struct rect r;          /* Marco completo, barra de título incluida. */
    struct surface content; /* Lo de adentro (solo la consola lo guarda). */
    bool visible;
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
static uint8_t last_buttons;
static int32_t cursor_x, cursor_y;

static void log_event(const char *what, const char *title) {
    /* Solo al puerto serie, para las pruebas: no ensucia la consola. */
    serial_write("[escritorio] ");
    serial_write(what);
    if (title != NULL) { serial_write(": "); serial_write(title); }
    serial_write("\r\n");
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

static struct rect content_rect(const struct window *w) {
    return (struct rect){ w->r.x + 1, w->r.y + TITLE_H, w->r.w - 2, w->r.h - TITLE_H - 1 };
}

static struct rect button_rect(const struct window *w, int i) {
    return (struct rect){ w->r.x + 12 + i * 20, w->r.y + 8, 12, 12 };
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
    gfx_text(s, x, y, "MONE", C_BORDER_FOCUS, c);
    gfx_text(s, x + 1, y, "MONE", C_BORDER_FOCUS, c); /* Negrita. */
    line(s, x + 48, y, "sistema operativo libre", C_TEXT_DIM, c);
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
    int32_t tw = gfx_text_width(w->title);
    struct rect title_clip = { r.x + 76, r.y, r.w - 86, TITLE_H };
    int32_t tx = r.x + (r.w - tw) / 2;
    if (tx < r.x + 76) tx = r.x + 76;
    gfx_text(&back, tx, r.y + 6, w->title, focused ? C_TEXT : C_TEXT_DIM, title_clip);

    struct rect c = content_rect(w);
    struct rect visible;
    if (!rect_intersect(c, screen, &visible)) return;
    if (w->kind == WIN_CONSOLE) {
        uint64_t flags = console_lock(); /* Que la terminal no escriba a medias. */
        gfx_blit(&back, c.x, c.y, &w->content, 0, 0, c.w, c.h, visible);
        console_unlock(flags);
    } else if (w->kind == WIN_ABOUT) {
        draw_about(&back, c);
    } else {
        draw_welcome(&back, c);
    }
}

/* El muelle: el botón M y un ícono por ventana, centrado abajo. */
static struct rect dock_rect(void) {
    int32_t n = 1 + window_count;
    int32_t w = 16 * 2 + n * DOCK_ICON + (n - 1) * 12 + 13;
    return (struct rect){ (back.w - w) / 2, back.h - DOCK_H + 8, w, DOCK_ICON + 16 };
}

/* slot 0 es el botón M; slot i + 1 es la ventana i. */
static struct rect dock_icon(int slot) {
    struct rect d = dock_rect();
    int32_t x = d.x + 16 + slot * (DOCK_ICON + 12) + (slot > 0 ? 13 : 0);
    return (struct rect){ x, d.y + 8, DOCK_ICON, DOCK_ICON };
}

static void draw_icon(struct rect r, int kind) {
    struct rect clip = r;
    if (kind < 0) { /* Botón M: degradado de colores. */
        gfx_round_gradient(&back, r, 12, RGB(0xff, 0x7a, 0x59), RGB(0x5b, 0x6c, 0xff));
        gfx_text_big(&back, r.x + 16, r.y + 8, "M", RGB(0xff, 0xff, 0xff), clip, 2);
        return;
    }
    if (kind == WIN_CONSOLE) {
        gfx_round_blend(&back, r, 12, RGB(0x1b, 0x1f, 0x27), 255);
        gfx_text(&back, r.x + 14, r.y + 16, ">_", RGB(0x6e, 0xe7, 0xa8), clip);
    } else if (kind == WIN_ABOUT) {
        gfx_round_gradient(&back, r, 12, RGB(0x6f, 0xa8, 0xff), RGB(0x3a, 0x6f, 0xe0));
        gfx_text_big(&back, r.x + 16, r.y + 8, "i", RGB(0xff, 0xff, 0xff), clip, 2);
    } else {
        gfx_round_gradient(&back, r, 12, RGB(0xff, 0xd8, 0x6b), RGB(0xff, 0xa8, 0x3a));
        gfx_text(&back, r.x + 8, r.y + 16, "Hola", RGB(0x5a, 0x33, 0x00), clip);
    }
}

static void draw_dock(void) {
    struct rect d = dock_rect();
    gfx_round_blend(&back, (struct rect){ d.x, d.y + 3, d.w, d.h }, 22, 0, 40); /* Sombra. */
    gfx_round_blend(&back, d, 22, RGB(0xf4, 0xf6, 0xfb), 150);
    draw_icon(dock_icon(0), -1);
    struct rect sep = dock_icon(1);
    gfx_fill(&back, (struct rect){ sep.x - 13, d.y + 14, 1, d.h - 28 }, RGB(0x9a, 0xa3, 0xb3));
    for (int i = 0; i < window_count; i++) {
        struct rect r = dock_icon(i + 1);
        draw_icon(r, windows[i].kind);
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
    gfx_text(&back, 38, 7, "M O N E", white, bar);
    /* Escritorios (por ahora uno). */
    struct rect tab = { 112, 4, 120, 22 };
    gfx_round_blend(&back, tab, 8, white, 235);
    gfx_text(&back, tab.x + 12, tab.y + 3, "Escritorio 1", RGB(0x1d, 0x23, 0x2b), tab);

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
    gfx_text(&back, es.x + 5, es.y, "ES", RGB(0x1d, 0x23, 0x2b), es);
    gfx_text(&back, lang.x + 38, 7, "EN", soft, lang);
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

static void raise(int idx) {
    int pos = -1;
    for (int i = 0; i < window_count; i++) if (order[i] == idx) pos = i;
    if (pos < 0) return;
    for (int i = pos; i < window_count - 1; i++) order[i] = order[i + 1];
    order[window_count - 1] = idx;
    windows[idx].visible = true;
    log_event("al frente", windows[idx].title);
}

static int window_at(int32_t x, int32_t y) {
    for (int i = window_count - 1; i >= 0; i--) {
        struct window *w = &windows[order[i]];
        if (w->visible && rect_contains(w->r, x, y)) return order[i];
    }
    return -1;
}

static void keep_on_screen(struct window *w) {
    /* La barra de título siempre queda al alcance del mouse. */
    int32_t max_y = back.h - DOCK_H - TITLE_H;
    if (w->r.y < TOPBAR_H) w->r.y = TOPBAR_H;
    if (w->r.y > max_y) w->r.y = max_y;
    if (w->r.x > back.w - 80) w->r.x = back.w - 80;
    if (w->r.x + w->r.w < 80) w->r.x = 80 - w->r.w;
}

static void on_press(int32_t x, int32_t y) {
    if (y < TOPBAR_H) return; /* La barra de arriba todavía no tiene menús. */
    if (rect_contains(dock_rect(), x, y)) {
        if (rect_contains(dock_icon(0), x, y)) { /* Botón M: "Acerca de". */
            raise(1);
            return;
        }
        for (int i = 0; i < window_count; i++) {
            if (rect_contains(dock_icon(i + 1), x, y)) {
                if (windows[i].visible && top_window() == i) {
                    windows[i].visible = false;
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

static void apply_mouse(const struct mouse_state *m) {
    cursor_x = m->x;
    cursor_y = m->y;
    bool left = m->buttons & MOUSE_LEFT, was_left = last_buttons & MOUSE_LEFT;
    if (left && !was_left) on_press(m->x, m->y);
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

static void desktop_thread(void *arg) {
    (void)arg;
    uint64_t last_clock = 0;
    while (!stopping) {
        handle_mouse();
        uint64_t now = timer_ticks();
        if (now - last_clock >= TIMER_HZ) { /* El reloj, una vez por segundo. */
            last_clock = now;
            dirty = true;
        }
        if (dirty) {
            dirty = false;
            compose();
        }
        thread_sleep_ms(16);
    }
    active = false;
    stopping = false;
    thread_exit();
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
    window_count = 3;
    for (int i = 0; i < window_count; i++) keep_on_screen(&windows[i]);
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
    for (int i = 0; i < window_count; i++) {
        order[i] = (i + 1) % window_count; /* La consola, al frente. */
        windows[i].visible = true;
    }
    order[window_count - 1] = 0;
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
