/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "console.h"
#include "heap.h"
#include "keyboard.h"
#include "pmm.h"
#include "process.h"
#include "programs.h"
#include "sched.h"
#include "timer.h"

#define LINE_MAX 256

static bool str_eq(const char *a, const char *b) {
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

/* Separa la primera palabra: devuelve el resto de la línea sin espacios iniciales. */
static char *split_word(char *line) {
    while (*line != '\0' && *line != ' ') {
        line++;
    }
    if (*line == ' ') {
        *line++ = '\0';
    }
    while (*line == ' ') {
        line++;
    }
    return line;
}

static void cmd_help(void) {
    kprintf("Comandos:\n"
            "  ayuda               muestra esta lista\n"
            "  eco <texto>         repite el texto\n"
            "  programas           lista los programas incluidos\n"
            "  ejecutar <programa> pone en marcha un programa (sin esperar)\n"
            "  esperar <programa>  lo pone en marcha y espera a que termine\n"
            "  ps                  lista hilos y procesos\n"
            "  memoria             muestra el uso de memoria\n"
            "  tiempo              tiempo desde el arranque\n"
            "  limpiar             borra la pantalla\n");
}

static void cmd_programs(void) {
    for (size_t i = 0; i < program_count; i++) {
        kprintf("  %-10s %s\n", programs[i].name, programs[i].description);
    }
}

static void cmd_run(const char *name, bool wait) {
    const struct program *prog = program_find(name);
    if (prog == NULL) {
        kprintf("No existe el programa '%s'. Escribe 'programas' para ver la lista.\n", name);
        return;
    }
    struct process *p = process_spawn(prog->name, prog->start, (size_t)(prog->end - prog->start));
    if (p == NULL) {
        kprintf("No se pudo cargar '%s'.\n", name);
        return;
    }
    kprintf("Proceso %d (%s) en marcha.\n", p->pid, p->name);
    if (wait) {
        int code = process_wait(p);
        kprintf("Proceso %d (%s) termino con codigo %d.\n", p->pid, p->name, code);
    }
}

static const char *thread_state_name(enum thread_state s) {
    switch (s) {
    case THREAD_READY:    return "listo";
    case THREAD_RUNNING:  return "ejecutando";
    case THREAD_SLEEPING: return "durmiendo";
    case THREAD_DEAD:     return "terminado";
    default:              return "?";
    }
}

static void cmd_ps(void) {
    kprintf("  HILO  ESTADO      PROCESO  NOMBRE\n");
    for (struct thread *t = sched_threads(); t != NULL; t = t->next) {
        if (t->process != NULL) {
            kprintf("  %4d  %-10s  %7d  %s\n", t->id, thread_state_name(t->state),
                    t->process->pid, t->name);
        } else {
            kprintf("  %4d  %-10s  %7s  %s\n", t->id, thread_state_name(t->state), "kernel", t->name);
        }
    }
    int finished = 0;
    for (struct process *p = process_list(); p != NULL; p = p->next) {
        if (p->state == PROCESS_EXITED) {
            finished++;
        }
    }
    kprintf("  Procesos terminados desde el arranque: %d\n", finished);
}

static void cmd_memory(void) {
    uint64_t total = pmm_total_pages() * 4;
    uint64_t free = pmm_free_pages() * 4;
    kprintf("  RAM: %lu KiB en total, %lu KiB libres, %lu KiB en uso\n", total, free, total - free);
    kprintf("  Monticulo del kernel: %lu KiB\n", heap_size() / 1024);
}

static void cmd_uptime(void) {
    uint64_t s = timer_ticks() / TIMER_HZ;
    kprintf("  %lu h %lu min %lu s desde el arranque (%lu cambios de contexto)\n",
            s / 3600, (s / 60) % 60, s % 60, sched_switches());
}

static void execute(char *line) {
    char *args = split_word(line);
    if (line[0] == '\0') {
        return;
    } else if (str_eq(line, "ayuda")) {
        cmd_help();
    } else if (str_eq(line, "eco")) {
        kprintf("Eco: %s\n", args);
    } else if (str_eq(line, "programas")) {
        cmd_programs();
    } else if (str_eq(line, "ejecutar")) {
        cmd_run(args, false);
    } else if (str_eq(line, "esperar")) {
        cmd_run(args, true);
    } else if (str_eq(line, "ps")) {
        cmd_ps();
    } else if (str_eq(line, "memoria")) {
        cmd_memory();
    } else if (str_eq(line, "tiempo")) {
        cmd_uptime();
    } else if (str_eq(line, "limpiar")) {
        kprintf("\x1b[2J\x1b[H");
    } else {
        kprintf("Comando desconocido: %s. Escribe 'ayuda'.\n", line);
    }
}

void shell_run(void) {
    char line[LINE_MAX];
    size_t len = 0;
    kprintf("\nConsola de MONE. Escribe 'ayuda' para ver los comandos.\nMONE> ");
    for (;;) {
        char c = keyboard_read_char();
        if (c == 0) {
            thread_sleep_ms(10);
            continue;
        }
        if (c == '\n') {
            line[len] = '\0';
            kprintf("\n");
            execute(line);
            len = 0;
            kprintf("MONE> ");
        } else if (c == '\b') {
            if (len > 0) {
                /* Borrar un carácter entero: en UTF-8, la ñ o la á ocupan dos bytes. */
                while (len > 0 && ((uint8_t)line[len - 1] & 0xc0) == 0x80) {
                    len--;
                }
                if (len > 0) {
                    len--;
                }
                kprintf("\b \b");
            }
        } else if (len + 1 < sizeof(line) && (uint8_t)c >= ' ') {
            line[len++] = c;
            console_putc(c);
        }
    }
}
