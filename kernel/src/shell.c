/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "firewall.h"
#include "wificmd.h"
#include "console.h"
#include "block.h"
#include "heap.h"
#include "keyboard.h"
#include "pci.h"
#include "pmm.h"
#include "desktop.h"
#include "net.h"
#include "nt.h"
#include "pe.h"
#include "process.h"
#include "programs.h"
#include "rtc.h"
#include "sched.h"
#include "timer.h"
#include "security.h"
#include "users.h"
#include "vfs.h"

#define LINE_MAX 256

static bool str_eq(const char *a, const char *b) {
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

/* Toma un argumento, que puede ir entre comillas ("plan de MONE.md").
 * Devuelve el argumento (terminado en '\0') y deja *rest en lo que sigue. */
static char *next_arg(char **rest) {
    char *p = *rest;
    while (*p == ' ') p++;
    char *start = p;
    if (*p == '"') {
        start = ++p;
        while (*p != '\0' && *p != '"') p++;
    } else {
        while (*p != '\0' && *p != ' ') p++;
    }
    if (*p != '\0') *p++ = '\0';
    while (*p == ' ') p++;
    *rest = p;
    return start;
}

/* Una sola ruta: entre comillas o el resto de la línea tal cual. */
static char *path_arg(char *args) {
    if (args[0] == '"') {
        return next_arg(&args);
    }
    size_t n = 0;
    while (args[n] != '\0') n++;
    while (n > 0 && args[n - 1] == ' ') args[--n] = '\0';
    return args;
}

/* Une carpeta y nombre: "/docs" + "a.txt" -> "/docs/a.txt". */
static void join_path(char *out, size_t size, const char *dir, const char *name) {
    size_t n = 0;
    for (const char *c = dir; *c != '\0' && n + 1 < size; c++) out[n++] = *c;
    if (n == 0 || out[n - 1] != '/') {
        if (n + 1 < size) out[n++] = '/';
    }
    for (const char *c = name; *c != '\0' && n + 1 < size; c++) out[n++] = *c;
    out[n] = '\0';
}

static const char *base_name(const char *path) {
    const char *end = path;
    while (*end != '\0') end++;
    while (end > path && end[-1] == '/') end--;
    const char *b = end;
    while (b > path && b[-1] != '/') b--;
    return b;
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
            "                      (nombre incluido, o ruta en el disco: /programas/saludo.elf;\n"
            "                       tambien programas de Windows, con argumentos:\n"
            "                       esperar cmd.exe /c dir)\n"
            "  dir [ruta]          lista una carpeta del disco\n"
            "  leer <archivo>      muestra un archivo de texto\n"
            "  escribir <archivo> <texto>   crea o reemplaza un archivo de texto\n"
            "  agregar <archivo> <texto>    agrega una linea al final\n"
            "  copiar <origen> <destino>    copia un archivo\n"
            "  mover <origen> <destino>     mueve o cambia de nombre\n"
            "  borrar <ruta>       borra un archivo o una carpeta vacia\n"
            "  carpeta <ruta>      crea una carpeta\n"
            "  espacio             espacio libre en los discos\n"
            "  suma <archivo>      suma de control CRC32 de un archivo\n"
            "                      (las rutas con espacios van entre comillas;\n"
            "                       los demas discos estan en /discos)\n"
            "  fecha               fecha y hora del reloj de la PC\n"
            "  discos              lista discos y particiones\n"
            "  pci                 lista los dispositivos PCI\n"
            "  ps                  lista hilos y procesos\n"
            "  memoria             muestra el uso de memoria\n"
            "  seguridad           muestra las protecciones contra ataques\n"
            "  red                 muestra las tarjetas de red y la direccion IP\n"
            "  ping <ip o nombre>  prueba si otra computadora responde\n"
            "  dns <nombre>        busca la direccion IP de un nombre (ejemplo.com)\n"
            "  descargar <url> [archivo]  descarga por http:// o https:// (y lo guarda)\n"
            "  conexiones          lista las conexiones TCP abiertas\n"
            "  wifi [buscar|conectar <red>|desconectar|guardadas|olvidar <red>]\n"
            "                      busca redes wifi y se conecta (las recuerda)\n"
            "  cortafuegos [bloquear|permitir <programa>]  quita o devuelve la red a un programa\n"
            "  quien               muestra con que usuario entraste\n"
            "  usuarios            lista los usuarios de esta PC\n"
            "  usuario-nuevo <n> [admin]  crea un usuario (solo administradores)\n"
            "  borrar-usuario <n>  borra un usuario (solo administradores)\n"
            "  contrasena          cambia tu contrasena\n"
            "  salir               cierra la sesion\n"
            "  aislado <programa>  abre un programa aislado: solo ve su carpeta y la tuya\n"
            "  tiempo              tiempo desde el arranque\n"
            "  rastreo             muestra (o deja de mostrar) las llamadas\n"
            "                      de los programas de Windows\n"
            "  escritorio          abre el escritorio con ventanas y mouse\n"
            "  texto               vuelve del escritorio a la pantalla de texto\n"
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
/* Un programa .exe que no está en /programas se busca en /sistema (ahí están
 * cmd.exe y los demás programas del sistema). */
static bool find_exe(const char *name, char *path, size_t size, void **data, size_t *len) {
    static const char *const folders[] = { "/programas/", "/sistema/" };
    for (size_t f = 0; f < 2; f++) {
        size_t n = 0;
        for (const char *c = folders[f]; *c != '\0' && n + 1 < size; c++) path[n++] = *c;
        for (const char *c = name; *c != '\0' && n + 1 < size; c++) path[n++] = *c;
        path[n] = '\0';
        if (vfs_read_all(path, data, len)) return true;
    }
    return false;
}

static struct process *start(const char *line, bool isolated) {
    /* "programa argumentos...": los argumentos son para programas de Windows. */
    char name[128];
    size_t nlen = 0;
    while (*line == ' ') line++;
    while (*line != '\0' && *line != ' ' && nlen + 1 < sizeof(name)) name[nlen++] = *line++;
    name[nlen] = '\0';
    while (*line == ' ') line++;
    const char *args = line;
    if (name[0] == '\0') {
        kprintf("Falta el nombre del programa.\n");
        return NULL;
    }
    if (!has_char(name, '/')) {
        const struct program *prog = program_find(name);
        if (prog != NULL) {
            /* Incluido en el kernel: aislado, no lee nada más que /sistema. */
            thread_current()->spawn_isolate_dir = isolated ? "/sistema" : NULL;
            struct process *p = process_spawn(prog->name, prog->start, (size_t)(prog->end - prog->start));
            thread_current()->spawn_isolate_dir = NULL;
            return p;
        }
    }

    char path[128];
    size_t len = 0;
    const char *parts[3] = { "", name, "" };
    if (!has_char(name, '/')) {
        parts[0] = "/programas/";
        parts[2] = has_char(name, '.') ? "" : ".elf"; /* "hola.exe" va tal cual. */
    }
    for (int i = 0; i < 3; i++) {
        for (const char *c = parts[i]; *c != '\0' && len + 1 < sizeof(path); c++) {
            path[len++] = *c;
        }
    }
    path[len] = '\0';

    void *data;
    size_t size;
    bool found = vfs_read_all(path, &data, &size);
    if (!found && !has_char(name, '/') && has_char(name, '.')) {
        found = find_exe(name, path, sizeof(path), &data, &size);
    }
    if (!found) {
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
    /* Aislada: su carpeta es la del programa (por ejemplo /programas/7-zip). */
    char app_dir[96];
    if (isolated) {
        if (vfs_normalize(path, app_dir, sizeof(app_dir)) < 0) {
            kfree(data);
            return NULL;
        }
        for (size_t i = 0, last = 0; ; i++) {
            if (app_dir[i] == '/') last = i;
            if (app_dir[i] == '\0') { app_dir[last > 0 ? last : 1] = '\0'; break; }
        }
        thread_current()->spawn_isolate_dir = app_dir;
    }
    struct nt_spawn_opts opts = { .args = args };
    struct process *p = pe_is_pe(data, size) ? nt_spawn_ex(pname, path, data, size, &opts)
                                             : process_spawn(pname, data, size);
    thread_current()->spawn_isolate_dir = NULL;
    kfree(data);
    return p;
}

static void cmd_run(const char *name, bool wait, bool isolated) {
    struct process *p = start(name, isolated);
    if (p == NULL) {
        kprintf("No se pudo poner en marcha '%s'.\n", name);
        return;
    }
    if (p->isolated) {
        bool sys = p->app_dir[0] == '\0' || (p->app_dir[1] == 's' && p->app_dir[2] == 'i'
                                              && p->app_dir[3] == 's' && p->app_dir[8] == '\0');
        kprintf("Proceso %d (%s) en marcha, aislado: solo ve /sistema%s%s y la carpeta de %s.\n",
                p->pid, p->name, sys ? "" : ", ", sys ? "" : p->app_dir, p->user.name);
    } else {
        kprintf("Proceso %d (%s) en marcha.\n", p->pid, p->name);
    }
    if (wait) {
        int code = process_wait(p);
        kprintf("Proceso %d (%s) termino con codigo %d.\n", p->pid, p->name, code);
    }
}

static bool dir_visit(const struct vfs_entry *e, void *ctx) {
    int *count = ctx;
    if (e->is_dir) {
        kprintf("  %-32s  <carpeta>\n", e->name);
    } else {
        kprintf("  %-32s  %lu bytes\n", e->name, e->size);
    }
    (*count)++;
    return true;
}

static void cmd_dir(const char *path) {
    if (vfs_mount_count() == 0) {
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
    int denied = path[0] != '\0' ? vfs_access(path, false) : 0;
    if (denied != 0) {
        kprintf("No se pudo leer '%s': %s.\n", path, vfs_error_text(denied));
        return;
    }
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

static void report(int err, const char *what, const char *path) {
    if (err != 0) {
        kprintf("No se pudo %s '%s': %s.\n", what, path, vfs_error_text(err));
    }
}

static void cmd_write(char *args, bool append) {
    char *path = next_arg(&args);
    if (path[0] == '\0') {
        kprintf("Uso: %s <archivo> <texto>\n", append ? "agregar" : "escribir");
        return;
    }
    size_t len = 0;
    while (args[len] != '\0') len++;
    args[len++] = '\n'; /* Cabe: la línea tiene espacio para el '\0'. */
    int err = vfs_write_all(path, args, len, append);
    report(err, "escribir", path);
    if (err == 0) {
        kprintf("Guardado: %s\n", path);
    }
}

/* Si el destino es una carpeta, el archivo va dentro con el mismo nombre. */
static const char *resolve_target(const char *src, const char *dst, char *buf, size_t size) {
    struct vfs_entry e;
    if (vfs_stat(dst, &e) && e.is_dir) {
        join_path(buf, size, dst, base_name(src));
        return buf;
    }
    return dst;
}

static void cmd_copy(char *args) {
    char *src = next_arg(&args);
    char *dst = next_arg(&args);
    if (src[0] == '\0' || dst[0] == '\0') {
        kprintf("Uso: copiar <origen> <destino>\n");
        return;
    }
    char target[256];
    const char *to = resolve_target(src, dst, target, sizeof(target));
    int err;
    struct vfs_file *in = vfs_open(src, VFS_READ, &err);
    if (in == NULL) {
        report(err, "abrir", src);
        return;
    }
    struct vfs_file *out = vfs_open(to, VFS_WRITE | VFS_CREATE | VFS_TRUNCATE, &err);
    if (out == NULL) {
        vfs_close(in);
        report(err, "crear", to);
        return;
    }
    uint8_t *buf = kmalloc(65536);
    uint64_t total = 0;
    for (;;) {
        int64_t n = buf != NULL ? vfs_read(in, buf, 65536) : -1;
        if (n <= 0) {
            err = (int)n;
            break;
        }
        int64_t w = vfs_write(out, buf, (uint64_t)n);
        if (w != n) {
            err = w < 0 ? (int)w : -1;
            break;
        }
        total += (uint64_t)n;
    }
    kfree(buf);
    vfs_close(in);
    vfs_close(out);
    if (err != 0) {
        report(err, "copiar a", to);
    } else {
        kprintf("Copiado: %s (%lu bytes)\n", to, total);
    }
}

static void cmd_move(char *args) {
    char *src = next_arg(&args);
    char *dst = next_arg(&args);
    if (src[0] == '\0' || dst[0] == '\0') {
        kprintf("Uso: mover <origen> <destino>\n");
        return;
    }
    char target[256];
    const char *to = resolve_target(src, dst, target, sizeof(target));
    int err = vfs_rename(src, to);
    report(err, "mover", src);
    if (err == 0) {
        kprintf("Movido a %s\n", to);
    }
}

static void cmd_remove(char *args) {
    char *path = path_arg(args);
    int err = vfs_remove(path);
    report(err, "borrar", path);
    if (err == 0) {
        kprintf("Borrado: %s\n", path);
    }
}

static void cmd_mkdir(char *args) {
    char *path = path_arg(args);
    int err = vfs_mkdir(path);
    report(err, "crear la carpeta", path);
    if (err == 0) {
        kprintf("Carpeta creada: %s\n", path);
    }
}

/* Suma de control CRC32 (la misma de zip y PNG) para comprobar archivos. */
static void cmd_checksum(char *args) {
    char *path = path_arg(args);
    int err;
    struct vfs_file *f = vfs_open(path, VFS_READ, &err);
    if (f == NULL) {
        report(err, "abrir", path);
        return;
    }
    uint8_t *buf = kmalloc(65536);
    uint32_t crc = 0xffffffff;
    uint64_t total = 0;
    int64_t n = -1;
    while (buf != NULL && (n = vfs_read(f, buf, 65536)) > 0) {
        for (int64_t i = 0; i < n; i++) {
            crc ^= buf[i];
            for (int b = 0; b < 8; b++) {
                crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
            }
        }
        total += (uint64_t)n;
    }
    kfree(buf);
    vfs_close(f);
    if (n < 0) {
        report((int)n, "leer", path);
        return;
    }
    kprintf("  CRC32 %08x  %lu bytes  %s\n", crc ^ 0xffffffff, total, path);
}

static void cmd_space(void) {
    if (vfs_mount_count() == 0) {
        kprintf("No hay ningun disco con archivos.\n");
        return;
    }
    for (int i = 0; i < vfs_mount_count(); i++) {
        uint64_t total;
        int64_t free;
        if (!vfs_space(vfs_mount_path(i), &total, &free)) continue;
        if (free >= 0) {
            kprintf("  %-16s %s: %lu KiB libres de %lu KiB\n", vfs_mount_path(i), vfs_mount_description(i),
                    (uint64_t)free / 1024, total / 1024);
        } else {
            kprintf("  %-16s %s: %lu KiB (solo lectura)\n", vfs_mount_path(i), vfs_mount_description(i), total / 1024);
        }
    }
}

static void cmd_date(void) {
    struct rtc_time t;
    if (!rtc_read(&t)) {
        kprintf("No se pudo leer el reloj.\n");
        return;
    }
    kprintf("  %02u/%02u/%04u %02u:%02u:%02u\n", t.day, t.month, t.year, t.hour, t.minute, t.second);
}

static void cmd_disks(void) {
    if (block_count() == 0) {
        kprintf("  No hay discos.\n");
    }
    for (int i = 0; i < block_count(); i++) {
        struct block_device *d = block_get(i);
        uint64_t mib = d->sector_count * d->sector_size / (1024 * 1024);
        const char *where = vfs_mount_point(d);
        if (d->parent == NULL) {
            kprintf("  %-10s %6lu MiB  %s%s%s%s\n", d->name, mib, d->model,
                    where ? " (montado en " : "", where ? where : "", where ? ")" : "");
        } else {
            kprintf("  %-10s %6lu MiB  particion %s%s%s%s\n", d->name, mib, d->partition_type,
                    where ? " (montada en " : "", where ? where : "", where ? ")" : "");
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
    case THREAD_SUSPENDED: return "suspendido";
    default:              return "?";
    }
}

static void cmd_ps(void) {
    kprintf("  HILO  ESTADO      PROCESO  NOMBRE\n");
    uint64_t flags = sched_lock();
    for (struct thread *t = sched_threads(); t != NULL; t = t->next) {
        if (t->process != NULL) {
            kprintf("  %4d  %-10s  %7d  %s (%s%s)\n", t->id, thread_state_name(t->state),
                    t->process->pid, t->name, t->process->user.name[0] ? t->process->user.name : "sistema",
                    t->process->isolated ? ", aislado" : "");
        } else {
            kprintf("  %4d  %-10s  %7s  %s\n", t->id, thread_state_name(t->state), "kernel", t->name);
        }
    }
    sched_unlock(flags);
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

static void cmd_security(void) {
    static const char *const estado[] = { "no disponible en este procesador", "activo" };
    kprintf("Protecciones de MONE:\n");
    kprintf("  SMEP (el kernel no ejecuta codigo de programas):  %s\n", estado[security_smep()]);
    kprintf("  SMAP (el kernel no toca memoria de programas):    %s\n", estado[security_smap()]);
    kprintf("  UMIP (los programas no ven tablas del kernel):    %s\n", estado[security_umip()]);
    kprintf("  Memoria de datos no ejecutable (NX):              activo\n");
    kprintf("  Pila del kernel protegida:                        activo\n");
    kprintf("  Direcciones al azar (ASLR) en .exe, .dll y pilas: activo\n");
    kprintf("  Kernel en direccion al azar (KASLR):              activo\n");
    kprintf("  /sistema protegido contra cambios:                activo\n");
    kprintf("  Usuarios con contrasena (PBKDF2-SHA-256):         %s\n",
            users_have_storage() ? "activo" : "sin disco: sesion de invitado");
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
    } else if (str_eq(line, "rastreo")) {
        /* Muestra cada llamada al sistema de los programas de Windows. */
        nt_trace = !nt_trace;
        kprintf("Rastreo de llamadas de Windows: %s\n", nt_trace ? "activado" : "desactivado");
    } else if (str_eq(line, "programas")) {
        cmd_programs();
    } else if (str_eq(line, "ejecutar")) {
        cmd_run(args, false, false);
    } else if (str_eq(line, "esperar")) {
        cmd_run(args, true, false);
    } else if (str_eq(line, "aislado")) {
        cmd_run(args, true, true);
    } else if (str_eq(line, "ps")) {
        cmd_ps();
    } else if (str_eq(line, "quien")) {
        users_cmd_whoami();
    } else if (str_eq(line, "usuarios")) {
        users_cmd_list();
    } else if (str_eq(line, "usuario-nuevo")) {
        users_cmd_add(args);
    } else if (str_eq(line, "borrar-usuario")) {
        users_cmd_remove(args);
    } else if (str_eq(line, "contrasena") || str_eq(line, "contraseña")) {
        users_cmd_password();
    } else if (str_eq(line, "salir")) {
        users_logout();
        users_console_login();
    } else if (str_eq(line, "seguridad")) {
        cmd_security();
    } else if (str_eq(line, "red")) {
        net_cmd_info();
    } else if (str_eq(line, "ping")) {
        net_cmd_ping(args);
    } else if (str_eq(line, "dns")) {
        net_cmd_dns(args);
    } else if (str_eq(line, "descargar")) {
        net_cmd_download(args);
    } else if (str_eq(line, "conexiones")) {
        net_cmd_tcp();
    } else if (str_eq(line, "cortafuegos")) {
        firewall_cmd(args);
    } else if (str_eq(line, "wifi")) {
        wifi_cmd(args);
    } else if (str_eq(line, "memoria")) {
        cmd_memory();
    } else if (str_eq(line, "tiempo")) {
        cmd_uptime();
    } else if (str_eq(line, "dir")) {
        cmd_dir(path_arg(args));
    } else if (str_eq(line, "leer")) {
        cmd_read(path_arg(args));
    } else if (str_eq(line, "escribir")) {
        cmd_write(args, false);
    } else if (str_eq(line, "agregar")) {
        cmd_write(args, true);
    } else if (str_eq(line, "copiar")) {
        cmd_copy(args);
    } else if (str_eq(line, "mover")) {
        cmd_move(args);
    } else if (str_eq(line, "borrar")) {
        cmd_remove(args);
    } else if (str_eq(line, "carpeta")) {
        cmd_mkdir(args);
    } else if (str_eq(line, "suma")) {
        cmd_checksum(args);
    } else if (str_eq(line, "espacio")) {
        cmd_space();
    } else if (str_eq(line, "fecha")) {
        cmd_date();
    } else if (str_eq(line, "discos")) {
        cmd_disks();
    } else if (str_eq(line, "pci")) {
        cmd_pci();
    } else if (str_eq(line, "escritorio")) {
        if (desktop_start()) {
            kprintf("Escritorio abierto. Escribe 'texto' para volver a la pantalla de texto.\n");
        }
    } else if (str_eq(line, "texto")) {
        if (desktop_active()) {
            desktop_stop();
            kprintf("De vuelta en la pantalla de texto.\n");
        } else {
            kprintf("Ya estas en la pantalla de texto.\n");
        }
    } else if (str_eq(line, "limpiar")) {
        kprintf("\x1b[2J\x1b[H");
    } else {
        kprintf("Comando desconocido: %s. Escribe 'ayuda'.\n", line);
    }
}

void shell_run(void) {
    char line[LINE_MAX];
    size_t len = 0;
    users_console_login();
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
