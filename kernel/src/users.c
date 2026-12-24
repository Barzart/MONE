/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Usuarios con contraseña.
 *
 *  - La lista está en /configuracion/usuarios.txt. Ningún programa puede
 *    leerla ni cambiarla (ver vfs.c): solo este archivo del kernel.
 *  - Las contraseñas no se guardan: se guarda PBKDF2-SHA-256 con una sal al
 *    azar de 16 bytes y PBKDF2_ITERATIONS vueltas (crypto.c).
 *  - El primer usuario que se crea es administrador. Solo un administrador
 *    crea o borra usuarios e instala en /programas.
 *  - Cada usuario tiene su carpeta /usuarios/<nombre>; los demás usuarios
 *    no pueden entrar en ella (los administradores sí).
 *  - Tras cada contraseña equivocada la consola espera cada vez más (1, 2,
 *    4... hasta 30 segundos), así probar contraseñas a mano no sirve. */
#include "users.h"
#include "console.h"
#include "crypto.h"
#include "heap.h"
#include "keyboard.h"
#include "process.h"
#include "random.h"
#include "sched.h"
#include "vfs.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

#define USERS_FILE        "/configuracion/usuarios.txt"
#define USERS_DIR         "/configuracion"
#define HOMES_DIR         "/usuarios"
#define MAX_USERS         32
#define SALT_SIZE         16
#define PBKDF2_ITERATIONS 200000
#define MIN_PASSWORD      6

struct account {
    char name[USER_NAME_MAX];
    bool admin;
    uint32_t iterations;
    uint8_t salt[SALT_SIZE];
    uint8_t hash[SHA256_SIZE];
};

static struct account accounts[MAX_USERS];
static int account_count;
static bool storage;              /* ¿Hay disco donde guardar? */
static struct identity console_id; /* Quién está en la consola. */
static struct identity system_id = { "sistema", true };

/* --- Utilidades --- */

static size_t str_len(const char *s) {
    size_t n = 0;
    while (s[n] != '\0') n++;
    return n;
}

static bool str_eq(const char *a, const char *b) {
    while (*a != '\0' && *a == *b) { a++; b++; }
    return *a == *b;
}

static void str_copy(char *dst, const char *src, size_t size) {
    size_t i = 0;
    for (; src[i] != '\0' && i + 1 < size; i++) dst[i] = src[i];
    dst[i] = '\0';
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool parse_hex(const char *s, size_t len, uint8_t *out, size_t n) {
    if (len != n * 2) return false;
    for (size_t i = 0; i < n; i++) {
        int hi = hex_value(s[i * 2]), lo = hex_value(s[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)(hi << 4 | lo);
    }
    return true;
}

static size_t put_hex(char *out, const uint8_t *b, size_t n) {
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[i * 2] = digits[b[i] >> 4];
        out[i * 2 + 1] = digits[b[i] & 15];
    }
    return n * 2;
}

/* Nombres: letras minúsculas sin acentos, números, '-' y '_'; de 1 a 20. */
static bool valid_name(const char *s) {
    size_t n = str_len(s);
    if (n == 0 || n > 20) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
    }
    return !str_eq(s, "sistema");
}

static struct account *find(const char *name) {
    for (int i = 0; i < account_count; i++) {
        if (str_eq(accounts[i].name, name)) return &accounts[i];
    }
    return NULL;
}

static int admin_count(void) {
    int n = 0;
    for (int i = 0; i < account_count; i++) n += accounts[i].admin;
    return n;
}

void users_home(const char *name, char *out, int size) {
    int pos = 0;
    const char *parts[3] = { HOMES_DIR, "/", name };
    for (int i = 0; i < 3; i++) {
        for (const char *p = parts[i]; *p != '\0' && pos + 1 < size; p++) out[pos++] = *p;
    }
    out[pos] = '\0';
}

/* --- Modo sistema: el kernel toca sus propios archivos protegidos --- */

void users_system_begin(void) { thread_current()->fs_system++; }
void users_system_end(void) { thread_current()->fs_system--; }
bool users_system_active(void) { return thread_current()->fs_system > 0; }

const struct identity *users_console(void) {
    return &console_id;
}

const struct identity *users_current(void) {
    if (users_system_active()) return &system_id;
    struct process *p = process_current();
    return p != NULL ? &p->user : &console_id;
}

bool users_have_storage(void) {
    return storage;
}

/* --- Archivo de usuarios --- */

static void load(void) {
    void *data;
    size_t size;
    account_count = 0;
    users_system_begin();
    bool ok = vfs_read_all(USERS_FILE, &data, &size);
    users_system_end();
    if (!ok) return;
    const char *s = data, *end = s + size;
    while (s < end && account_count < MAX_USERS) {
        const char *line = s;
        while (s < end && *s != '\n') s++;
        const char *line_end = s;
        if (s < end) s++;
        if (line == line_end || *line == '#') continue;
        /* nombre:admin|normal:vueltas:sal:hash */
        const char *field[5];
        size_t flen[5];
        int nf = 0;
        const char *f = line;
        for (const char *c = line; c <= line_end && nf < 5; c++) {
            if (c == line_end || *c == ':') {
                field[nf] = f;
                flen[nf] = (size_t)(c - f);
                nf++;
                f = c + 1;
            }
        }
        if (nf != 5 || flen[0] == 0 || flen[0] >= USER_NAME_MAX) continue;
        struct account a;
        memset(&a, 0, sizeof(a));
        memcpy(a.name, field[0], flen[0]);
        a.admin = flen[1] == 5 && field[1][0] == 'a';
        for (size_t i = 0; i < flen[2] && field[2][i] >= '0' && field[2][i] <= '9'; i++) {
            a.iterations = a.iterations * 10 + (uint32_t)(field[2][i] - '0');
        }
        if (!valid_name(a.name) || a.iterations == 0 || a.iterations > 10000000
         || !parse_hex(field[3], flen[3], a.salt, SALT_SIZE)
         || !parse_hex(field[4], flen[4], a.hash, SHA256_SIZE) || find(a.name) != NULL) {
            continue;
        }
        accounts[account_count++] = a;
    }
    kfree(data);
}

static bool save(void) {
    size_t cap = 128 + (size_t)account_count * 160;
    char *buf = kmalloc(cap);
    if (buf == NULL) return false;
    size_t pos = 0;
    const char *head = "# Usuarios de MONE: nombre:rol:vueltas:sal:PBKDF2-SHA-256. No editar.\n";
    memcpy(buf, head, str_len(head));
    pos += str_len(head);
    for (int i = 0; i < account_count; i++) {
        struct account *a = &accounts[i];
        size_t n = str_len(a->name);
        memcpy(buf + pos, a->name, n);
        pos += n;
        const char *role = a->admin ? ":admin:" : ":normal:";
        memcpy(buf + pos, role, str_len(role));
        pos += str_len(role);
        char digits[12];
        int d = 0;
        uint32_t it = a->iterations;
        do { digits[d++] = (char)('0' + it % 10); it /= 10; } while (it != 0);
        while (d > 0) buf[pos++] = digits[--d];
        buf[pos++] = ':';
        pos += put_hex(buf + pos, a->salt, SALT_SIZE);
        buf[pos++] = ':';
        pos += put_hex(buf + pos, a->hash, SHA256_SIZE);
        buf[pos++] = '\n';
    }
    users_system_begin();
    vfs_mkdir(USERS_DIR);
    int err = vfs_write_all(USERS_FILE, buf, pos, false);
    users_system_end();
    crypto_wipe(buf, cap);
    kfree(buf);
    return err == 0;
}

static void set_password(struct account *a, const char *password) {
    a->iterations = PBKDF2_ITERATIONS;
    random_bytes(a->salt, SALT_SIZE);
    pbkdf2_sha256(password, str_len(password), a->salt, SALT_SIZE, a->iterations, a->hash, SHA256_SIZE);
}

static bool check_password(const struct account *a, const char *password) {
    uint8_t h[SHA256_SIZE];
    pbkdf2_sha256(password, str_len(password), a->salt, SALT_SIZE, a->iterations, h, SHA256_SIZE);
    bool ok = crypto_equal(h, a->hash, SHA256_SIZE);
    crypto_wipe(h, sizeof(h));
    return ok;
}

void users_init(void) {
    storage = vfs_mount_count() > 0;
    if (storage) load();
}

/* --- Leer de la consola --- */

/* Lee una línea. secret: muestra '*' en lugar de las letras. */
void users_read_line(char *buf, size_t size, bool secret) {
    size_t len = 0;
    for (;;) {
        char c = keyboard_read_char();
        if (c == 0) {
            thread_sleep_ms(10);
            continue;
        }
        if (c == '\n') break;
        if (c == '\b') {
            if (len > 0) {
                while (len > 0 && ((uint8_t)buf[len - 1] & 0xc0) == 0x80) len--;
                if (len > 0) len--;
                kprintf("\b \b");
            }
        } else if (len + 1 < size && (uint8_t)c >= ' ') {
            buf[len++] = c;
            /* Un carácter de varios bytes (ñ) muestra un solo asterisco. */
            if (!secret) console_putc(c);
            else if (((uint8_t)c & 0xc0) != 0x80) console_putc('*');
        }
    }
    buf[len] = '\0';
    kprintf("\n");
}

/* Pide una contraseña nueva dos veces. false si no coinciden o es corta. */
static bool ask_new_password(char *out, size_t size) {
    char again[USER_PASS_MAX];
    kprintf("Contrasena nueva (al menos %d letras): ", MIN_PASSWORD);
    users_read_line(out, size, true);
    kprintf("Repite la contrasena: ");
    users_read_line(again, sizeof(again), true);
    bool ok = true;
    if (str_len(out) < MIN_PASSWORD) {
        kprintf("La contrasena es muy corta.\n");
        ok = false;
    } else if (!str_eq(out, again)) {
        kprintf("Las contrasenas no coinciden.\n");
        ok = false;
    }
    crypto_wipe(again, sizeof(again));
    return ok;
}

static bool make_home(const char *name) {
    char home[64];
    users_home(name, home, sizeof(home));
    users_system_begin();
    vfs_mkdir(HOMES_DIR);
    int err = vfs_mkdir(home);
    users_system_end();
    return err == 0 || err == -3; /* FAT_ERR_EXISTS */
}

static bool create_account(const char *name, bool admin, const char *password) {
    if (account_count >= MAX_USERS) return false;
    struct account *a = &accounts[account_count];
    memset(a, 0, sizeof(*a));
    str_copy(a->name, name, USER_NAME_MAX);
    a->admin = admin;
    set_password(a, password);
    account_count++;
    if (!save()) {
        account_count--;
        return false;
    }
    make_home(name);
    return true;
}

static void enter(const struct account *a) {
    str_copy(console_id.name, a->name, USER_NAME_MAX);
    console_id.admin = a->admin;
    kprintf("Sesion iniciada: %s%s. Tu carpeta es %s/%s.\n", a->name,
            a->admin ? " (administrador)" : "", HOMES_DIR, a->name);
}

/* Primera vez: no hay usuarios. Se crea el administrador. */
static void first_user(void) {
    kprintf("\nBienvenida a MONE. Crea tu usuario: sera el administrador de esta PC.\n");
    for (;;) {
        char name[USER_NAME_MAX], pass[USER_PASS_MAX];
        kprintf("Nombre de usuario (minusculas, numeros, - y _): ");
        users_read_line(name, sizeof(name), false);
        if (!valid_name(name)) {
            kprintf("Ese nombre no sirve. Usa de 1 a 20 letras minusculas sin acentos o numeros.\n");
            continue;
        }
        if (!ask_new_password(pass, sizeof(pass))) {
            crypto_wipe(pass, sizeof(pass));
            continue;
        }
        bool ok = create_account(name, true, pass);
        crypto_wipe(pass, sizeof(pass));
        if (!ok) {
            kprintf("No se pudo guardar el usuario en el disco.\n");
            continue;
        }
        enter(find(name));
        return;
    }
}

void users_console_login(void) {
    if (!storage) {
        /* Sin disco no hay nada que proteger ni donde guardar usuarios. */
        str_copy(console_id.name, "invitado", USER_NAME_MAX);
        console_id.admin = true;
        kprintf("Sin disco: sesion de invitado (no se guarda nada).\n");
        return;
    }
    if (account_count == 0) {
        first_user();
        return;
    }
    static unsigned failures;
    for (;;) {
        char name[USER_NAME_MAX], pass[USER_PASS_MAX];
        kprintf("\nIniciar sesion en MONE\nUsuario: ");
        users_read_line(name, sizeof(name), false);
        kprintf("Contrasena: ");
        users_read_line(pass, sizeof(pass), true);
        struct account *a = find(name);
        /* Si el usuario no existe se calcula igual, para que el tiempo no
         * diga qué nombres existen. */
        bool ok = check_password(a != NULL ? a : &accounts[0], pass) && a != NULL;
        crypto_wipe(pass, sizeof(pass));
        if (ok) {
            failures = 0;
            enter(a);
            return;
        }
        failures++;
        uint64_t wait = 1000ULL << (failures - 1 < 5 ? failures - 1 : 5);
        if (wait > 30000) wait = 30000;
        kprintf("Usuario o contrasena incorrectos. Espera %lu segundos.\n", wait / 1000);
        thread_sleep_ms(wait);
    }
}

void users_logout(void) {
    kprintf("Sesion de %s cerrada.\n", console_id.name);
    memset(&console_id, 0, sizeof(console_id));
}

/* --- Comandos --- */

void users_cmd_whoami(void) {
    kprintf("Eres %s%s.\n", console_id.name, console_id.admin ? " (administrador)" : "");
}

void users_cmd_list(void) {
    if (!storage) {
        kprintf("Sin disco no hay usuarios.\n");
        return;
    }
    for (int i = 0; i < account_count; i++) {
        kprintf("  %-20s %s\n", accounts[i].name, accounts[i].admin ? "administrador" : "usuario");
    }
}

static char *next_word(char **args) {
    char *s = *args;
    while (*s == ' ') s++;
    char *w = s;
    while (*s != '\0' && *s != ' ') s++;
    if (*s != '\0') *s++ = '\0';
    *args = s;
    return w;
}

static bool need_admin(void) {
    if (!storage) {
        kprintf("Sin disco no se pueden guardar usuarios.\n");
        return false;
    }
    if (!console_id.admin) {
        kprintf("Solo un administrador puede hacer eso.\n");
        return false;
    }
    return true;
}

void users_cmd_add(char *args) {
    char *name = next_word(&args);
    char *role = next_word(&args);
    if (name[0] == '\0') {
        kprintf("Uso: usuario-nuevo <nombre> [admin]\n");
        return;
    }
    if (!need_admin()) return;
    if (!valid_name(name)) {
        kprintf("Ese nombre no sirve. Usa de 1 a 20 letras minusculas sin acentos o numeros.\n");
        return;
    }
    if (find(name) != NULL) {
        kprintf("Ya existe el usuario %s.\n", name);
        return;
    }
    if (account_count >= MAX_USERS) {
        kprintf("No caben mas usuarios (maximo %d).\n", MAX_USERS);
        return;
    }
    char pass[USER_PASS_MAX];
    if (ask_new_password(pass, sizeof(pass))) {
        bool admin = str_eq(role, "admin");
        if (create_account(name, admin, pass)) {
            kprintf("Usuario %s creado%s.\n", name, admin ? " (administrador)" : "");
        } else {
            kprintf("No se pudo guardar el usuario en el disco.\n");
        }
    }
    crypto_wipe(pass, sizeof(pass));
}

void users_cmd_remove(char *args) {
    char *name = next_word(&args);
    if (name[0] == '\0') {
        kprintf("Uso: borrar-usuario <nombre>\n");
        return;
    }
    if (!need_admin()) return;
    struct account *a = find(name);
    if (a == NULL) {
        kprintf("No existe el usuario %s.\n", name);
        return;
    }
    if (str_eq(name, console_id.name)) {
        kprintf("No puedes borrar tu propio usuario.\n");
        return;
    }
    if (a->admin && admin_count() == 1) {
        kprintf("Es el unico administrador: no se puede borrar.\n");
        return;
    }
    struct account removed = *a;
    *a = accounts[account_count - 1];
    account_count--;
    if (!save()) {
        accounts[account_count++] = removed;
        kprintf("No se pudo guardar el cambio en el disco.\n");
        return;
    }
    crypto_wipe(&removed, sizeof(removed));
    kprintf("Usuario %s borrado. Su carpeta %s/%s se conserva.\n", name, HOMES_DIR, name);
}

void users_cmd_password(void) {
    if (!storage) {
        kprintf("Sin disco no hay contrasenas.\n");
        return;
    }
    struct account *a = find(console_id.name);
    if (a == NULL) return;
    char pass[USER_PASS_MAX];
    kprintf("Contrasena actual: ");
    users_read_line(pass, sizeof(pass), true);
    bool ok = check_password(a, pass);
    crypto_wipe(pass, sizeof(pass));
    if (!ok) {
        kprintf("La contrasena actual no es correcta.\n");
        thread_sleep_ms(2000);
        return;
    }
    if (!ask_new_password(pass, sizeof(pass))) {
        crypto_wipe(pass, sizeof(pass));
        return;
    }
    struct account old = *a;
    set_password(a, pass);
    crypto_wipe(pass, sizeof(pass));
    if (!save()) {
        *a = old;
        kprintf("No se pudo guardar el cambio en el disco.\n");
    } else {
        kprintf("Contrasena cambiada.\n");
    }
    crypto_wipe(&old, sizeof(old));
}
