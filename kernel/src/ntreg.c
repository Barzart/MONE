/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Registro de Windows, en memoria: claves y valores que los programas leen y
 * escriben con RegOpenKey, RegSetValue... Todos los programas ven el mismo
 * registro mientras la PC esté encendida; todavía no se guarda en el disco.
 *
 * Los nombres se guardan en UTF-16, como los ven los programas, y se comparan
 * sin distinguir mayúsculas. Hay límites de tamaño para que un programa no
 * pueda llenar la memoria del kernel. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "heap.h"
#include "nt.h"
#include "ntsection.h"
#include "process.h"
#include "sched.h"
#include "usercopy.h"
#include "utf8.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

#define REG_NAME_MAX      255          /* Caracteres de un nombre de clave o valor. */
#define REG_PATH_MAX      1024         /* Caracteres de una ruta completa. */
#define REG_DATA_MAX      (256 * 1024) /* Bytes de un valor. */
#define REG_TOTAL_MAX     (8u << 20)   /* Bytes de todo el registro. */
#define REG_INFO_MAX      (512 * 1024) /* Respuesta más grande que se arma. */

#define STATUS_KEY_DELETED          0xc000017cu
#define STATUS_CANNOT_DELETE        0xc0000121u
#define STATUS_NO_MORE_ENTRIES_REG  0x8000001au
#define STATUS_BUFFER_TOO_SMALL_REG 0xc0000023u
#define STATUS_OBJECT_PATH_SYNTAX_BAD 0xc000003bu

#define REG_SZ     1
#define REG_DWORD  4

struct reg_value {
    uint16_t name[REG_NAME_MAX];
    uint32_t name_len;     /* Caracteres. */
    uint32_t type;
    uint32_t size;
    uint8_t *data;
    struct reg_value *next;
};

struct reg_key {
    struct ntobj obj;      /* El árbol tiene una referencia; cada handle, otra. */
    uint16_t name[REG_NAME_MAX];
    uint32_t name_len;
    struct reg_key *parent;
    struct reg_key *children;
    struct reg_key *next;  /* Siguiente hermana. */
    struct reg_value *values;
    uint32_t subkeys, nvalues;
    uint64_t write_time;
    bool deleted;
};

static struct reg_key *root;  /* \Registry */
static size_t total_bytes;
static volatile bool busy;

/* Un solo programa a la vez modifica o recorre el árbol. Nadie termina con
 * el candado tomado: los hilos se terminan al volver hacia el programa. */
static void lock(void) {
    for (;;) {
        uint64_t flags;
        __asm__ volatile ("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
        bool got = !busy;
        busy = true;
        if (flags & 0x200) __asm__ volatile ("sti");
        if (got) return;
        thread_yield();
    }
}

static void unlock(void) {
    busy = false;
}

static void put32(uint8_t *b, uint32_t v) { memcpy(b, &v, 4); }
static void put64(uint8_t *b, uint64_t v) { memcpy(b, &v, 8); }

static uint16_t fold(uint16_t c) {
    return (uint16_t)unicode_fold(c);
}

static bool same_name(const uint16_t *a, uint32_t alen, const uint16_t *b, uint32_t blen) {
    if (alen != blen) return false;
    for (uint32_t i = 0; i < alen; i++) {
        if (fold(a[i]) != fold(b[i])) return false;
    }
    return true;
}

/* --- Árbol --- */

static void lock(void);
static void unlock(void);

/* Se llama al soltar la última referencia (nunca con el candado tomado). */
static void key_destroy(struct ntobj *o) {
    struct reg_key *k = (struct reg_key *)o;
    lock();
    total_bytes -= sizeof(*k);
    unlock();
    kfree(k);
}

static void free_values(struct reg_key *k) {
    struct reg_value *v = k->values;
    while (v != NULL) {
        struct reg_value *next = v->next;
        total_bytes -= sizeof(*v) + v->size;
        kfree(v->data);
        kfree(v);
        v = next;
    }
    k->values = NULL;
    k->nvalues = 0;
}

static struct reg_key *find_child(struct reg_key *k, const uint16_t *name, uint32_t len) {
    for (struct reg_key *c = k->children; c != NULL; c = c->next) {
        if (same_name(c->name, c->name_len, name, len)) return c;
    }
    return NULL;
}

static struct reg_key *add_child(struct reg_key *k, const uint16_t *name, uint32_t len) {
    if (len == 0 || len > REG_NAME_MAX || total_bytes + sizeof(struct reg_key) > REG_TOTAL_MAX) return NULL;
    struct reg_key *c = kzalloc(sizeof(*c));
    if (c == NULL) return NULL;
    ntobj_init(&c->obj, NT_KEY, key_destroy);
    memcpy(c->name, name, len * 2);
    c->name_len = len;
    c->parent = k;
    c->write_time = nt_system_time();
    /* Al final de la lista: la enumeración sale en orden de creación. */
    struct reg_key **link = &k->children;
    while (*link != NULL) link = &(*link)->next;
    *link = c;
    k->subkeys++;
    total_bytes += sizeof(*c);
    return c;
}

static struct reg_value *find_value(struct reg_key *k, const uint16_t *name, uint32_t len) {
    for (struct reg_value *v = k->values; v != NULL; v = v->next) {
        if (same_name(v->name, v->name_len, name, len)) return v;
    }
    return NULL;
}

/* Convierte texto ASCII a UTF-16 (para las claves iniciales). */
static uint32_t ascii16(const char *s, uint16_t *out) {
    uint32_t n = 0;
    while (s[n] != '\0' && n < REG_NAME_MAX) {
        out[n] = (uint8_t)s[n];
        n++;
    }
    return n;
}

/* Crea (si falta) la ruta separada por '\' bajo k. */
static struct reg_key *ensure_path(struct reg_key *k, const char *path) {
    uint16_t part[REG_NAME_MAX];
    while (k != NULL && *path != '\0') {
        uint32_t n = 0;
        while (*path != '\0' && *path != '\\' && n < REG_NAME_MAX) part[n++] = (uint8_t)*path++;
        if (*path == '\\') path++;
        struct reg_key *c = find_child(k, part, n);
        k = c != NULL ? c : add_child(k, part, n);
    }
    return k;
}

static bool set_value(struct reg_key *k, const uint16_t *name, uint32_t len, uint32_t type,
                      const uint8_t *data, uint32_t size) {
    if (len > REG_NAME_MAX || size > REG_DATA_MAX) return false;
    struct reg_value *v = find_value(k, name, len);
    size_t old = v != NULL ? v->size : 0;
    size_t add = (v == NULL ? sizeof(*v) : 0) + size;
    if (total_bytes - old + add > REG_TOTAL_MAX) return false;
    uint8_t *copy = NULL;
    if (size > 0) {
        copy = kmalloc(size);
        if (copy == NULL) return false;
        memcpy(copy, data, size);
    }
    if (v == NULL) {
        v = kzalloc(sizeof(*v));
        if (v == NULL) {
            kfree(copy);
            return false;
        }
        memcpy(v->name, name, len * 2);
        v->name_len = len;
        struct reg_value **link = &k->values;
        while (*link != NULL) link = &(*link)->next;
        *link = v;
        k->nvalues++;
    }
    kfree(v->data);
    v->data = copy;
    v->size = size;
    v->type = type;
    total_bytes = total_bytes - old + add;
    k->write_time = nt_system_time();
    return true;
}

static void set_string(struct reg_key *k, const char *name, const char *text) {
    uint16_t n[REG_NAME_MAX], t[REG_NAME_MAX + 1];
    uint32_t nl = ascii16(name, n), tl = ascii16(text, t);
    t[tl] = 0;
    set_value(k, n, nl, REG_SZ, (const uint8_t *)t, (tl + 1) * 2);
}

static void set_dword(struct reg_key *k, const char *name, uint32_t value) {
    uint16_t n[REG_NAME_MAX];
    uint32_t nl = ascii16(name, n);
    set_value(k, n, nl, REG_DWORD, (const uint8_t *)&value, 4);
}

/* Las claves que existen desde el arranque. */
static bool init(void) {
    if (root != NULL) return true;
    root = kzalloc(sizeof(*root));
    if (root == NULL) return false;
    ntobj_init(&root->obj, NT_KEY, key_destroy);
    root->name_len = ascii16("REGISTRY", root->name);
    root->write_time = nt_system_time();
    total_bytes = sizeof(*root);
    ensure_path(root, "Machine\\Software\\Classes");
    ensure_path(root, "Machine\\System\\CurrentControlSet\\Control");
    ensure_path(root, "Machine\\Hardware");
    ensure_path(root, "User\\.Default");
    ensure_path(root, "User\\S-1-5-21-0-0-0-1000\\Software");
    ensure_path(root, "User\\S-1-5-21-0-0-0-1000\\Environment");
    struct reg_key *v = ensure_path(root, "Machine\\Software\\Microsoft\\Windows NT\\CurrentVersion");
    if (v != NULL) {
        set_string(v, "ProductName", "MONE");
        set_string(v, "CurrentVersion", "6.3");
        set_string(v, "CurrentBuild", "19045");
        set_string(v, "CurrentBuildNumber", "19045");
        set_dword(v, "CurrentMajorVersionNumber", 10);
        set_dword(v, "CurrentMinorVersionNumber", 0);
        set_string(v, "RegisteredOwner", "MONE");
        set_string(v, "SystemRoot", "C:\\windows");
    }
    return true;
}

/* --- Nombres que llegan de los programas --- */

/* Lee un UNICODE_STRING del programa. */
static ntstatus get_name(uint64_t ustr, uint16_t *out, uint32_t max, uint32_t *len) {
    uint16_t bytes;
    uint64_t buf;
    if (ustr == 0) {
        *len = 0;
        return STATUS_SUCCESS;
    }
    if (!copy_from_user(&bytes, ustr, 2) || !get_user64(ustr + 8, &buf)) return STATUS_ACCESS_VIOLATION;
    if (bytes & 1) return STATUS_INVALID_PARAMETER;
    if (bytes / 2 > max) return STATUS_OBJECT_NAME_INVALID;
    if (!copy_from_user(out, buf, bytes)) return STATUS_ACCESS_VIOLATION;
    *len = bytes / 2;
    return STATUS_SUCCESS;
}

static struct reg_key *key_from_handle(uint64_t h) {
    return (struct reg_key *)nt_handle_get(process_current(), h, NT_KEY);
}

/* Sigue la ruta del OBJECT_ATTRIBUTES. Con create, crea la última parte si
 * falta (las anteriores deben existir). Devuelve la clave con una referencia
 * nueva. Se llama con el candado tomado. */
static ntstatus walk(struct reg_key *start, const uint16_t *path, uint32_t len, bool create,
                     bool *created, struct reg_key **out) {
    struct reg_key *k = start;
    uint32_t i = 0;
    if (k == NULL) {
        /* Ruta absoluta: \Registry\... */
        if (len == 0 || path[0] != '\\') return STATUS_OBJECT_PATH_SYNTAX_BAD;
        i = 1;
        uint32_t s = i;
        while (i < len && path[i] != '\\') i++;
        if (!same_name(path + s, i - s, root->name, root->name_len)) return STATUS_OBJECT_PATH_NOT_FOUND;
        k = root;
    }
    if (k->deleted) return STATUS_KEY_DELETED;
    while (i < len) {
        while (i < len && path[i] == '\\') i++;
        if (i >= len) break;
        uint32_t s = i;
        while (i < len && path[i] != '\\') i++;
        uint32_t n = i - s;
        if (n > REG_NAME_MAX) return STATUS_OBJECT_NAME_INVALID;
        struct reg_key *c = find_child(k, path + s, n);
        bool last = true;
        for (uint32_t j = i; j < len; j++) {
            if (path[j] != '\\') {
                last = false;
                break;
            }
        }
        if (c == NULL) {
            if (!create || !last) return STATUS_OBJECT_NAME_NOT_FOUND;
            c = add_child(k, path + s, n);
            if (c == NULL) return STATUS_INSUFFICIENT_RESOURCES;
            if (created != NULL) *created = true;
        }
        k = c;
    }
    ntobj_ref(&k->obj);
    *out = k;
    return STATUS_SUCCESS;
}

/* Apps aisladas (etapa 7b): solo cambian el registro del usuario
 * (\Registry\User), no el de la máquina, que ven todos los programas. */
static bool may_write(const struct reg_key *k) {
    struct process *p = process_current();
    if (p == NULL || !p->isolated) return true;
    while (k->parent != NULL && k->parent->parent != NULL) k = k->parent;
    static const uint16_t user[] = { 'U', 's', 'e', 'r' };
    return k->parent != NULL && same_name(k->name, k->name_len, user, 4);
}

/* Quita una clave recién creada que no tiene hijos ni valores. Con el candado. */
static void unlink_new_key(struct reg_key *k) {
    struct reg_key **link = &k->parent->children;
    while (*link != k) link = &(*link)->next;
    *link = k->next;
    k->parent->subkeys--;
    k->deleted = true;
    ntobj_unref(&k->obj); /* La referencia del árbol. */
}

/* Abre o crea la clave de attr y devuelve un handle en out. */
static ntstatus open_key(uint64_t out, uint64_t attr, bool create, uint64_t disposition) {
    if (!init()) return STATUS_NO_MEMORY;
    uint64_t rootdir = 0, name = 0;
    if (attr == 0 || !get_user64(attr + 8, &rootdir) || !get_user64(attr + 16, &name)) {
        return STATUS_ACCESS_VIOLATION;
    }
    uint16_t *path = kmalloc(REG_PATH_MAX * 2);
    if (path == NULL) return STATUS_NO_MEMORY;
    uint32_t len;
    ntstatus st = get_name(name, path, REG_PATH_MAX, &len);
    struct reg_key *k = NULL;
    bool created = false;
    if (st == STATUS_SUCCESS) {
        struct reg_key *start = NULL;
        if (rootdir != 0 && (start = key_from_handle(rootdir)) == NULL) st = STATUS_INVALID_HANDLE;
        if (st == STATUS_SUCCESS) {
            lock();
            st = walk(start, path, len, create, &created, &k);
            if (st == STATUS_SUCCESS && created && !may_write(k)) {
                unlink_new_key(k);
                ntobj_unref(&k->obj); /* La de walk. */
                k = NULL;
                st = STATUS_ACCESS_DENIED;
            }
            unlock();
        }
    }
    kfree(path);
    if (st != STATUS_SUCCESS) return st;
    st = nt_return_handle(process_current(), &k->obj, out);
    ntobj_unref(&k->obj);
    if (st == STATUS_SUCCESS && disposition != 0) put_user32(disposition, created ? 1 : 2);
    return st;
}

/* NtCreateKey(*key, access, attr, index, class, options, *disposition) */
ntstatus nt_NtCreateKey(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    return open_key(a[0], a[2], true, a[6]);
}

/* NtOpenKey(*key, access, attr) */
ntstatus nt_NtOpenKey(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    return open_key(a[0], a[2], false, 0);
}

/* NtOpenKeyEx(*key, access, attr, options) */
ntstatus nt_NtOpenKeyEx(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    return open_key(a[0], a[2], false, 0);
}

/* --- Respuestas de consulta: se arman en el kernel y se copian --- */

/* Copia la respuesta (que empieza con una parte fija de min bytes). */
static ntstatus reply(const uint8_t *b, size_t n, size_t min, uint64_t buf, uint64_t len, uint64_t ret_len) {
    len = (uint32_t)len;
    if (ret_len != 0 && !put_user32(ret_len, (uint32_t)n)) return STATUS_ACCESS_VIOLATION;
    if (len < min) return STATUS_BUFFER_TOO_SMALL_REG;
    size_t copy = len < n ? len : n;
    if (!copy_to_user(buf, b, copy)) return STATUS_ACCESS_VIOLATION;
    return len < n ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
}

/* KEY_VALUE_*_INFORMATION. Devuelve el tamaño, o 0 si la clase no existe. */
static size_t value_info(const struct reg_value *v, uint32_t cls, uint8_t *b, size_t *min) {
    size_t nb = v->name_len * 2;
    switch (cls) {
    case 0: /* KeyValueBasicInformation */
        put32(b, 0);
        put32(b + 4, v->type);
        put32(b + 8, (uint32_t)nb);
        memcpy(b + 12, v->name, nb);
        *min = 12;
        return 12 + nb;
    case 1: { /* KeyValueFullInformation */
        size_t off = (20 + nb + 7) & ~7ull;
        put32(b, 0);
        put32(b + 4, v->type);
        put32(b + 8, (uint32_t)off);
        put32(b + 12, v->size);
        put32(b + 16, (uint32_t)nb);
        memcpy(b + 20, v->name, nb);
        memset(b + 20 + nb, 0, off - 20 - nb);
        memcpy(b + off, v->data, v->size);
        *min = 20;
        return off + v->size;
    }
    case 2: /* KeyValuePartialInformation */
        put32(b, 0);
        put32(b + 4, v->type);
        put32(b + 8, v->size);
        memcpy(b + 12, v->data, v->size);
        *min = 12;
        return 12 + v->size;
    default:
        return 0;
    }
}

static ntstatus reply_value(const struct reg_value *v, uint32_t cls, uint64_t buf, uint64_t len, uint64_t ret_len) {
    uint8_t *b = kmalloc(32 + REG_NAME_MAX * 2 + v->size);
    if (b == NULL) return STATUS_NO_MEMORY;
    size_t min = 0, n = value_info(v, cls, b, &min);
    ntstatus st = n == 0 ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS;
    unlock();
    if (st == STATUS_SUCCESS) st = reply(b, n, min, buf, len, ret_len);
    kfree(b);
    return st;
}

/* NtQueryValueKey(key, name, class, info, length, *result_len) */
ntstatus nt_NtQueryValueKey(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct reg_key *k = key_from_handle(a[0]);
    if (k == NULL) return STATUS_INVALID_HANDLE;
    uint16_t name[REG_NAME_MAX];
    uint32_t len;
    ntstatus st = get_name(a[1], name, REG_NAME_MAX, &len);
    if (st != STATUS_SUCCESS) return st;
    lock();
    struct reg_value *v = k->deleted ? NULL : find_value(k, name, len);
    if (v == NULL) {
        unlock();
        return k->deleted ? STATUS_KEY_DELETED : STATUS_OBJECT_NAME_NOT_FOUND;
    }
    return reply_value(v, (uint32_t)a[2], a[3], a[4], a[5]); /* Suelta el candado. */
}

/* NtEnumerateValueKey(key, index, class, info, length, *result_len) */
ntstatus nt_NtEnumerateValueKey(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct reg_key *k = key_from_handle(a[0]);
    if (k == NULL) return STATUS_INVALID_HANDLE;
    lock();
    struct reg_value *v = k->deleted ? NULL : k->values;
    for (uint32_t i = 0; v != NULL && i < (uint32_t)a[1]; i++) v = v->next;
    if (v == NULL) {
        unlock();
        return k->deleted ? STATUS_KEY_DELETED : STATUS_NO_MORE_ENTRIES_REG;
    }
    return reply_value(v, (uint32_t)a[2], a[3], a[4], a[5]);
}

/* NtSetValueKey(key, name, index, type, data, size) */
ntstatus nt_NtSetValueKey(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct reg_key *k = key_from_handle(a[0]);
    if (k == NULL) return STATUS_INVALID_HANDLE;
    uint16_t name[REG_NAME_MAX];
    uint32_t len, size = (uint32_t)a[5];
    ntstatus st = get_name(a[1], name, REG_NAME_MAX, &len);
    if (st != STATUS_SUCCESS) return st;
    if (size > REG_DATA_MAX) return STATUS_INSUFFICIENT_RESOURCES;
    uint8_t *data = size > 0 ? kmalloc(size) : NULL;
    if (size > 0 && data == NULL) return STATUS_NO_MEMORY;
    if (!copy_from_user(data, a[4], size)) {
        kfree(data);
        return STATUS_ACCESS_VIOLATION;
    }
    lock();
    if (!may_write(k)) st = STATUS_ACCESS_DENIED;
    else if (k->deleted) st = STATUS_KEY_DELETED;
    else if (!set_value(k, name, len, (uint32_t)a[3], data, size)) st = STATUS_INSUFFICIENT_RESOURCES;
    unlock();
    kfree(data);
    return st;
}

/* NtDeleteValueKey(key, name) */
ntstatus nt_NtDeleteValueKey(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct reg_key *k = key_from_handle(a[0]);
    if (k == NULL) return STATUS_INVALID_HANDLE;
    uint16_t name[REG_NAME_MAX];
    uint32_t len;
    ntstatus st = get_name(a[1], name, REG_NAME_MAX, &len);
    if (st != STATUS_SUCCESS) return st;
    if (!may_write(k)) return STATUS_ACCESS_DENIED;
    lock();
    st = STATUS_OBJECT_NAME_NOT_FOUND;
    for (struct reg_value **link = &k->values; !k->deleted && *link != NULL; link = &(*link)->next) {
        struct reg_value *v = *link;
        if (same_name(v->name, v->name_len, name, len)) {
            *link = v->next;
            k->nvalues--;
            total_bytes -= sizeof(*v) + v->size;
            kfree(v->data);
            kfree(v);
            k->write_time = nt_system_time();
            st = STATUS_SUCCESS;
            break;
        }
    }
    unlock();
    return st;
}

/* KEY_*_INFORMATION de una clave. */
static size_t key_info(const struct reg_key *k, uint32_t cls, uint8_t *b, size_t *min) {
    size_t nb = k->name_len * 2;
    switch (cls) {
    case 0: /* KeyBasicInformation */
        put64(b, k->write_time);
        put32(b + 8, 0);
        put32(b + 12, (uint32_t)nb);
        memcpy(b + 16, k->name, nb);
        *min = 16;
        return 16 + nb;
    case 1: /* KeyNodeInformation */
        put64(b, k->write_time);
        put32(b + 8, 0);
        put32(b + 12, 0xffffffffu); /* Sin clase. */
        put32(b + 16, 0);
        put32(b + 20, (uint32_t)nb);
        memcpy(b + 24, k->name, nb);
        *min = 24;
        return 24 + nb;
    case 2: { /* KeyFullInformation */
        uint32_t max_name = 0, max_vname = 0, max_data = 0;
        for (const struct reg_key *c = k->children; c != NULL; c = c->next) {
            if (c->name_len * 2 > max_name) max_name = c->name_len * 2;
        }
        for (const struct reg_value *v = k->values; v != NULL; v = v->next) {
            if (v->name_len * 2 > max_vname) max_vname = v->name_len * 2;
            if (v->size > max_data) max_data = v->size;
        }
        put64(b, k->write_time);
        put32(b + 8, 0);
        put32(b + 12, 0xffffffffu);
        put32(b + 16, 0);
        put32(b + 20, k->subkeys);
        put32(b + 24, max_name);
        put32(b + 28, 0);
        put32(b + 32, k->nvalues);
        put32(b + 36, max_vname);
        put32(b + 40, max_data);
        *min = 44;
        return 44;
    }
    case 4: { /* KeyCachedInformation */
        uint32_t max_name = 0, max_vname = 0, max_data = 0;
        for (const struct reg_key *c = k->children; c != NULL; c = c->next) {
            if (c->name_len * 2 > max_name) max_name = c->name_len * 2;
        }
        for (const struct reg_value *v = k->values; v != NULL; v = v->next) {
            if (v->name_len * 2 > max_vname) max_vname = v->name_len * 2;
            if (v->size > max_data) max_data = v->size;
        }
        put64(b, k->write_time);
        put32(b + 8, 0);
        put32(b + 12, k->subkeys);
        put32(b + 16, max_name);
        put32(b + 20, k->nvalues);
        put32(b + 24, max_vname);
        put32(b + 28, max_data);
        put32(b + 32, (uint32_t)nb);
        *min = 40;
        return 40;
    }
    case 3: { /* KeyNameInformation: la ruta completa, \REGISTRY\... */
        const struct reg_key *chain[64];
        int depth = 0;
        for (const struct reg_key *c = k; c != NULL && depth < 64; c = c->parent) chain[depth++] = c;
        size_t pos = 4;
        for (int i = depth - 1; i >= 0; i--) {
            uint16_t sep = '\\';
            memcpy(b + pos, &sep, 2);
            memcpy(b + pos + 2, chain[i]->name, chain[i]->name_len * 2);
            pos += 2 + chain[i]->name_len * 2;
        }
        put32(b, (uint32_t)(pos - 4));
        *min = 4;
        return pos;
    }
    default:
        return 0;
    }
}

static ntstatus reply_key(const struct reg_key *k, uint32_t cls, uint64_t buf, uint64_t len, uint64_t ret_len) {
    uint8_t *b = kmalloc(64 + 64 * (REG_NAME_MAX + 1) * 2);
    if (b == NULL) {
        unlock();
        return STATUS_NO_MEMORY;
    }
    size_t min = 0, n = key_info(k, cls, b, &min);
    unlock();
    ntstatus st = n == 0 ? STATUS_INVALID_PARAMETER : reply(b, n, min, buf, len, ret_len);
    kfree(b);
    return st;
}

/* NtEnumerateKey(key, index, class, info, length, *result_len) */
ntstatus nt_NtEnumerateKey(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct reg_key *k = key_from_handle(a[0]);
    if (k == NULL) return STATUS_INVALID_HANDLE;
    lock();
    struct reg_key *c = k->deleted ? NULL : k->children;
    for (uint32_t i = 0; c != NULL && i < (uint32_t)a[1]; i++) c = c->next;
    if (c == NULL) {
        unlock();
        return k->deleted ? STATUS_KEY_DELETED : STATUS_NO_MORE_ENTRIES_REG;
    }
    return reply_key(c, (uint32_t)a[2], a[3], a[4], a[5]);
}

/* NtQueryKey(key, class, info, length, *result_len) */
ntstatus nt_NtQueryKey(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct reg_key *k = key_from_handle(a[0]);
    if (k == NULL) return STATUS_INVALID_HANDLE;
    lock();
    if (k->deleted) {
        unlock();
        return STATUS_KEY_DELETED;
    }
    return reply_key(k, (uint32_t)a[1], a[2], a[3], a[4]);
}

/* NtDeleteKey(key): solo si no tiene subclaves. */
ntstatus nt_NtDeleteKey(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct reg_key *k = key_from_handle(a[0]);
    if (k == NULL) return STATUS_INVALID_HANDLE;
    ntstatus st = STATUS_SUCCESS;
    if (!may_write(k)) return STATUS_ACCESS_DENIED;
    lock();
    if (k->deleted) st = STATUS_KEY_DELETED;
    else if (k->children != NULL || k->parent == NULL || k->parent->parent == NULL
             || k->parent->parent->parent == NULL) {
        st = STATUS_CANNOT_DELETE; /* Con subclaves, o una de las raíces (\Registry\Machine...). */
    } else {
        struct reg_key **link = &k->parent->children;
        while (*link != k) link = &(*link)->next;
        *link = k->next;
        k->parent->subkeys--;
        k->parent->write_time = nt_system_time();
        k->deleted = true;
        free_values(k);
    }
    unlock();
    if (st == STATUS_SUCCESS) ntobj_unref(&k->obj); /* La referencia del árbol. */
    return st;
}

/* NtFlushKey(key): no hay nada que escribir todavía. */
ntstatus nt_NtFlushKey(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    return key_from_handle(a[0]) != NULL ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
