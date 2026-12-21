/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Cortafuegos por programa: un administrador puede quitarle la red a un
 * programa ("cortafuegos bloquear 7zfm"). Las reglas van en
 * /configuracion/cortafuegos.txt (un nombre por línea), que solo el kernel
 * puede leer o escribir, así que un programa no puede desbloquearse solo.
 *
 * El nombre es el del archivo del programa, sin carpeta ni extensión y sin
 * mayúsculas. Para que un programa bloqueado no pueda saltarse la regla
 * abriendo una copia suya con otro nombre, sus hijos (y los hijos de esos)
 * también quedan sin red. Las reglas se revisan en cada llamada de red, así
 * que bloquear corta enseguida las conexiones que ya estaban abiertas. */
#include "firewall.h"
#include "console.h"
#include "heap.h"
#include "process.h"
#include "spinlock.h"
#include "users.h"
#include "vfs.h"

#define RULES_FILE "/configuracion/cortafuegos.txt"
#define RULES_DIR  "/configuracion"
#define MAX_RULES  64
#define NAME_MAX   32

static struct spinlock fw_lock;
static char rules[MAX_RULES][NAME_MAX];
static int rule_count;

/* Pasa a la forma de las reglas: minúsculas, hasta el primer punto. Falla
 * si queda vacío o trae algo que no sea letra, número, '-' o '_'. */
static bool normalize(const char *in, char out[NAME_MAX]) {
    int n = 0;
    for (; in[n] != '\0' && in[n] != '.'; n++) {
        char c = in[n];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok || n + 1 >= NAME_MAX) return false;
        out[n] = c;
    }
    out[n] = '\0';
    return n > 0;
}

static int find_locked(const char *name) {
    for (int i = 0; i < rule_count; i++) {
        int j = 0;
        while (rules[i][j] != '\0' && rules[i][j] == name[j]) j++;
        if (rules[i][j] == '\0' && name[j] == '\0') return i;
    }
    return -1;
}

static bool listed(const char *pname) {
    char name[NAME_MAX];
    if (!normalize(pname, name)) return false;
    uint64_t f = spin_lock(&fw_lock);
    bool r = find_locked(name) >= 0;
    spin_unlock(&fw_lock, f);
    return r;
}

bool firewall_denies(const struct process *p) {
    return p->net_blocked || listed(p->name);
}

bool firewall_inherits_block(const struct process *parent) {
    return parent != NULL && firewall_denies(parent);
}

void firewall_init(void) {
    void *data;
    size_t size;
    users_system_begin();
    bool ok = vfs_read_all(RULES_FILE, &data, &size);
    users_system_end();
    if (!ok) return;
    const char *s = data, *end = s + size;
    uint64_t f = spin_lock(&fw_lock);
    while (s < end && rule_count < MAX_RULES) {
        char line[NAME_MAX + 1];
        int n = 0;
        bool too_long = false;
        while (s < end && *s != '\n') {
            if (*s != '\r') {
                if (n < NAME_MAX) line[n++] = *s; else too_long = true;
            }
            s++;
        }
        if (s < end) s++;
        line[n] = '\0';
        char name[NAME_MAX];
        if (n == 0 || line[0] == '#' || too_long || !normalize(line, name)) continue;
        if (find_locked(name) < 0) {
            for (int i = 0; i < NAME_MAX; i++) rules[rule_count][i] = name[i];
            rule_count++;
        }
    }
    spin_unlock(&fw_lock, f);
    kfree(data);
}

/* Guarda las reglas. Devuelve false si no hay disco donde escribirlas. */
static bool save(void) {
    char *buf = kmalloc(MAX_RULES * (NAME_MAX + 1) + 64);
    if (buf == NULL) return false;
    size_t pos = 0;
    static const char head[] = "# Programas sin red (cortafuegos de MONE)\n";
    for (size_t i = 0; head[i] != '\0'; i++) buf[pos++] = head[i];
    uint64_t f = spin_lock(&fw_lock);
    for (int i = 0; i < rule_count; i++) {
        for (int j = 0; rules[i][j] != '\0'; j++) buf[pos++] = rules[i][j];
        buf[pos++] = '\n';
    }
    spin_unlock(&fw_lock, f);
    users_system_begin();
    vfs_mkdir(RULES_DIR);
    int err = vfs_write_all(RULES_FILE, buf, pos, false);
    users_system_end();
    kfree(buf);
    return err == 0;
}

static bool word_is(const char *s, const char *a, const char *b) {
    for (const char *w = a; ; w = b) {
        int i = 0;
        while (w[i] != '\0' && s[i] == w[i]) i++;
        if (w[i] == '\0' && s[i] == '\0') return true;
        if (w == b) return false;
    }
}

void firewall_cmd(char *args) {
    while (*args == ' ') args++;
    char *verb = args;
    while (*args != '\0' && *args != ' ') args++;
    if (*args != '\0') *args++ = '\0';
    while (*args == ' ') args++;
    char *prog = args;
    while (*args != '\0' && *args != ' ') args++;
    *args = '\0';

    if (verb[0] == '\0') {
        uint64_t f = spin_lock(&fw_lock);
        int count = rule_count;
        char copy[MAX_RULES][NAME_MAX];
        for (int i = 0; i < count; i++) {
            for (int j = 0; j < NAME_MAX; j++) copy[i][j] = rules[i][j];
        }
        spin_unlock(&fw_lock, f);
        if (count == 0) {
            kprintf("Cortafuegos: todos los programas pueden usar la red.\n");
        } else {
            kprintf("Cortafuegos: estos programas no pueden usar la red:\n");
            for (int i = 0; i < count; i++) kprintf("  %s\n", copy[i]);
        }
        kprintf("Las apps aisladas tampoco tienen red.\n");
        return;
    }
    bool block = word_is(verb, "bloquear", "block");
    bool allow = word_is(verb, "permitir", "allow");
    if (!block && !allow) {
        kprintf("Uso: cortafuegos [bloquear|permitir <programa>]\n");
        return;
    }
    if (!users_console()->admin) {
        kprintf("Solo un administrador puede cambiar el cortafuegos.\n");
        return;
    }
    char name[NAME_MAX];
    if (!normalize(prog, name)) {
        kprintf("Nombre de programa no valido: usa el nombre del archivo, por ejemplo 'internet'.\n");
        return;
    }
    uint64_t f = spin_lock(&fw_lock);
    int at = find_locked(name);
    bool changed = false, full = false;
    if (block && at < 0) {
        if (rule_count < MAX_RULES) {
            for (int i = 0; i < NAME_MAX; i++) rules[rule_count][i] = name[i];
            rule_count++;
            changed = true;
        } else {
            full = true;
        }
    } else if (allow && at >= 0) {
        for (int i = at; i + 1 < rule_count; i++) {
            for (int j = 0; j < NAME_MAX; j++) rules[i][j] = rules[i + 1][j];
        }
        rule_count--;
        changed = true;
    }
    spin_unlock(&fw_lock, f);
    if (full) {
        kprintf("El cortafuegos ya tiene %d programas bloqueados (el maximo).\n", MAX_RULES);
        return;
    }
    if (block) {
        kprintf(changed ? "'%s' ya no puede usar la red.\n" : "'%s' ya estaba bloqueado.\n", name);
    } else {
        kprintf(changed ? "'%s' puede usar la red otra vez.\n" : "'%s' no estaba bloqueado.\n", name);
    }
    if (changed && !save()) {
        kprintf("Aviso: no hay disco para guardarlo; se olvida al reiniciar.\n");
    }
}
