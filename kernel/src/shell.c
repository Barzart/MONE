/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "console.h"
#include "block.h"
#include "heap.h"
#include "keyboard.h"
#include "pci.h"
#include "pmm.h"
#include "process.h"
#include "programs.h"
#include "sched.h"
#include "timer.h"
#include "vfs.h"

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
            "                      (nombre incluido, o ruta en el disco: /programas/saludo.elf)\n"
            "  dir [ruta]          lista una carpeta del disco\n"
            "  leer <archivo>      muestra un archivo de texto\n"
            "  discos              lista discos y particiones\n"
            "  pci                 lista los dispositivos PCI\n"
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

static bool has_char(const char *s, char c) {
    for (; *s != '\0'; s++) {
        if (*s == c) return true;
    }
    return false;
}

/* Programa incluido en el kernel, o archivo ELF del disco. Un nombre sin "/"
 * se busca primero entre los incluidos y luego en /programas/<nombre>.elf. */
static struct process *start(const char *name) {
    if (name[0] == '\0') {
        kprintf("Falta el nombre del programa.\n");
        return NULL;
    }
    if (!has_char(name, '/')) {
        const struct program *prog = program_find(name);
        if (prog != NULL) {
            return process_spawn(prog->name, prog->start, (size_t)(prog->end - prog->start));
        }
    }

    char path[128];
    size_t len = 0;
    const char *parts[3] = { "", name, "" };
    if (!has_char(name, '/')) {
        parts[0] = "/programas/";
        parts[2] = ".elf";
    }
    for (int i = 0; i < 3; i++) {
        for (const char *c = parts[i]; *c != '\0' && len + 1 < sizeof(path); c++) {
            path[len++] = *c;
        }
    }
    path[len] = '\0';

    void *data;
    size_t size;
    if (!vfs_read_all(path, &data, &size)) {
        kprintf("No existe el programa '%s'. Escribe 'programas' o 'dir /programas'.\n", name);
        return NULL;
    }
    /* Nombre del proceso: el del archivo sin carpeta ni extensión. */
    const char *base = path;
    for (const char *c = path; *c != '\0'; c++) {
        if (*c == '/') base = c + 1;
    }
    char pname[32];
    size_t n = 0;
    for (; base[n] != '\0' && base[n] != '.' && n + 1 < sizeof(pname); n++) {
        pname[n] = base[n];
    }
    pname[n] = '\0';
    struct process *p = process_spawn(pname, data, size);
    kfree(data);
    return p;
}

static void cmd_run(const char *name, bool wait) {
    struct process *p = start(name);
    if (p == NULL) {
        kprintf("No se pudo poner en marcha '%s'.\n", name);
        return;
    }
    kprintf("Proceso %d (%s) en marcha.\n", p->pid, p->name);
    if (wait) {
        int code = process_wait(p);
        kprintf("Proceso %d (%s) termino con codigo %d.\n", p->pid, p->name, code);
    }
}

static bool dir_visit(const struct fat_entry *e, void *ctx) {
    int *count = ctx;
    if (e->is_dir) {
        kprintf("  %-32s  <carpeta>\n", e->name);
    } else {
        kprintf("  %-32s  %u bytes\n", e->name, e->size);
    }
    (*count)++;
    return true;
}

static void cmd_dir(const char *path) {
    if (vfs_root_device() == NULL) {
        kprintf("No hay ningun disco con archivos.\n");
        return;
    }
    if (path[0] == '\0') {
        path = "/";
    }
    int count = 0;
    if (!vfs_list(path, dir_visit, &count)) {
        kprintf("No existe la carpeta '%s'.\n", path);
        return;
    }
    kprintf("  %d elementos\n", count);
}

static void cmd_read(const char *path) {
    void *data;
    size_t size;
    if (path[0] == '\0' || !vfs_read_all(path, &data, &size)) {
        kprintf("No se pudo leer '%s'.\n", path);
        return;
    }
    const char *text = data;
    size_t shown = size < 4096 ? size : 4096;
    for (size_t i = 0; i < shown; i++) {
        char c = text[i];
        if (c == '\n' || c == '\t' || (uint8_t)c >= ' ') {
            console_putc(c);
        }
    }
    if (shown > 0 && text[shown - 1] != '\n') {
        console_putc('\n');
    }
    if (shown < size) {
        kprintf("[... %lu bytes mas]\n", (uint64_t)(size - shown));
    }
    kfree(data);
}

static void cmd_disks(void) {
    if (block_count() == 0) {
        kprintf("  No hay discos.\n");
    }
    for (int i = 0; i < block_count(); i++) {
        struct block_device *d = block_get(i);
        uint64_t mib = d->sector_count * d->sector_size / (1024 * 1024);
        if (d->parent == NULL) {
            kprintf("  %-10s %6lu MiB  %s\n", d->name, mib, d->model);
        } else {
            kprintf("  %-10s %6lu MiB  particion %s%s\n", d->name, mib, d->partition_type,
                    d == vfs_root_device() ? " (montada en /)" : "");
        }
    }
}

static void cmd_pci(void) {
    for (int i = 0; i < pci_device_count(); i++) {
        struct pci_device *d = pci_get(i);
        kprintf("  %02x:%02x.%x  %04x:%04x  %s\n", d->bus, d->slot, d->function,
                d->vendor, d->device, pci_class_name(d));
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
    } else if (str_eq(line, "dir")) {
        cmd_dir(args);
    } else if (str_eq(line, "leer")) {
        cmd_read(args);
    } else if (str_eq(line, "discos")) {
        cmd_disks();
    } else if (str_eq(line, "pci")) {
        cmd_pci();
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
