/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Núcleo de la compatibilidad con Windows: objetos, handles, el reparto de
 * las llamadas al sistema de ntdll y utilidades (cadenas, rutas, caché de
 * archivos del sistema). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "console.h"
#include "desktop.h"
#include "monenet.h"
#include "netsock.h"
#include "moneui.h"
#include "heap.h"
#include "nt.h"
#include "ntsection.h"
#include "process.h"
#include "sched.h"
#include "serial.h"
#include "usercopy.h"
#include "utf8.h"
#include "vfs.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

#define STATUS_INVALID_SYSTEM_SERVICE 0xc000001cu
#define MAX_HANDLES 4096

/* --- Objetos --- */

void ntobj_init(struct ntobj *o, enum nt_type type, void (*destroy)(struct ntobj *)) {
    o->type = type;
    o->refs = 1;
    o->destroy = destroy;
}

void ntobj_ref(struct ntobj *o) {
    __atomic_add_fetch(&o->refs, 1, __ATOMIC_SEQ_CST);
}

void ntobj_unref(struct ntobj *o) {
    if (__atomic_sub_fetch(&o->refs, 1, __ATOMIC_SEQ_CST) == 0) {
        if (o->destroy != NULL) o->destroy(o);
        else kfree(o);
    }
}

/* --- Handles: múltiplos de 4 empezando en 4, como en Windows --- */

ntstatus nt_handle_new(struct process *p, struct ntobj *o, uint64_t *handle) {
    uint32_t i = 0;
    while (i < p->handle_count && p->handles[i] != NULL) i++;
    if (i == p->handle_count) {
        if (p->handle_count >= MAX_HANDLES) return STATUS_NO_MEMORY;
        uint32_t n = p->handle_count == 0 ? 32 : p->handle_count * 2;
        struct ntobj **h = kzalloc(n * sizeof(*h));
        if (h == NULL) return STATUS_NO_MEMORY;
        if (p->handles != NULL) memcpy(h, p->handles, p->handle_count * sizeof(*h));
        kfree(p->handles);
        p->handles = h;
        p->handle_count = n;
    }
    ntobj_ref(o);
    p->handles[i] = o;
    *handle = (uint64_t)(i + 1) * 4;
    return STATUS_SUCCESS;
}

struct ntobj *nt_handle_get(struct process *p, uint64_t handle, enum nt_type type) {
    if (handle == NT_CURRENT_PROCESS) {
        return (type == 0 || type == NT_PROCESS) ? p->self : NULL;
    }
    if (handle == NT_CURRENT_THREAD) {
        struct ntobj *t = nt_thread_object(thread_current());
        return (type == 0 || type == NT_THREAD) ? t : NULL;
    }
    if ((handle & 3) != 0 || handle == 0 || handle / 4 > p->handle_count) return NULL;
    struct ntobj *o = p->handles[handle / 4 - 1];
    if (o == NULL || (type != 0 && o->type != type)) return NULL;
    return o;
}

ntstatus nt_handle_close(struct process *p, uint64_t handle) {
    if (handle == NT_CURRENT_PROCESS || handle == NT_CURRENT_THREAD) return STATUS_SUCCESS;
    if ((handle & 3) != 0 || handle == 0 || handle / 4 > p->handle_count) return STATUS_INVALID_HANDLE;
    struct ntobj *o = p->handles[handle / 4 - 1];
    if (o == NULL) return STATUS_INVALID_HANDLE;
    p->handles[handle / 4 - 1] = NULL;
    ntobj_unref(o);
    return STATUS_SUCCESS;
}

void nt_handles_close_all(struct process *p) {
    for (uint32_t i = 0; i < p->handle_count; i++) {
        if (p->handles[i] != NULL) {
            struct ntobj *o = p->handles[i];
            p->handles[i] = NULL;
            ntobj_unref(o);
        }
    }
    kfree(p->handles);
    p->handles = NULL;
    p->handle_count = 0;
}

/* Crea un handle y lo escribe en la dirección del programa. */
ntstatus nt_return_handle(struct process *p, struct ntobj *o, uint64_t out) {
    uint64_t h;
    ntstatus st = nt_handle_new(p, o, &h);
    if (st != STATUS_SUCCESS) return st;
    if (!put_user64(out, h)) {
        nt_handle_close(p, h);
        return STATUS_ACCESS_VIOLATION;
    }
    return STATUS_SUCCESS;
}

/* NtClose(handle) */
ntstatus nt_NtClose(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    return nt_handle_close(process_current(), a[0]);
}

/* NtDuplicateObject(src_process, src, dst_process, *dst, access, attributes, options) */
ntstatus nt_NtDuplicateObject(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct process *p = process_current();
    struct ntobj *self = p->self;
    if (nt_handle_get(p, a[0], NT_PROCESS) != self) return STATUS_NOT_IMPLEMENTED;
    if (a[2] != 0 && nt_handle_get(p, a[2], NT_PROCESS) != self) return STATUS_NOT_IMPLEMENTED;
    struct ntobj *o = nt_handle_get(p, a[1], 0);
    if (o == NULL) return STATUS_INVALID_HANDLE;
    ntstatus st = STATUS_SUCCESS;
    if (a[3] != 0) st = nt_return_handle(p, o, a[3]);
    if ((a[6] & 1) /* DUPLICATE_CLOSE_SOURCE */) nt_handle_close(p, a[1]);
    return st;
}

/* NtCompareObjects(h1, h2) */
ntstatus nt_NtCompareObjects(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct process *p = process_current();
    struct ntobj *o1 = nt_handle_get(p, a[0], 0), *o2 = nt_handle_get(p, a[1], 0);
    if (o1 == NULL || o2 == NULL) return STATUS_INVALID_HANDLE;
    return o1 == o2 ? STATUS_SUCCESS : 0xc00001acu; /* STATUS_NOT_SAME_OBJECT */
}

/* NtSetInformationObject: se acepta (herencia y protección de handles). */
ntstatus nt_NtSetInformationObject(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    return nt_handle_get(process_current(), a[0], 0) != NULL ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}

/* --- Cadenas --- */

bool nt_get_ustring(uint64_t ustr, char *out, size_t size, size_t *len_out) {
    uint16_t len;
    uint64_t buf;
    if (ustr == 0 || !copy_from_user(&len, ustr, 2) || !get_user64(ustr + 8, &buf)) return false;
    len &= ~1u;
    uint16_t *tmp = kmalloc(len + 2);
    if (tmp == NULL) return false;
    if (!copy_from_user(tmp, buf, len)) {
        kfree(tmp);
        return false;
    }
    utf16_to_utf8(tmp, len / 2, out, size);
    kfree(tmp);
    if (len_out != NULL) {
        size_t n = 0;
        while (out[n] != '\0') n++;
        *len_out = n;
    }
    return true;
}

static size_t str_len(const char *s) {
    size_t n = 0;
    while (s[n] != '\0') n++;
    return n;
}

static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

static bool starts_ci(const char *s, const char *prefix) {
    while (*prefix != '\0') {
        if (lower(*s) != lower(*prefix)) return false;
        s++;
        prefix++;
    }
    return true;
}

ntstatus nt_get_object_name(uint64_t attr, char *out, size_t size) {
    uint64_t root = 0, name = 0;
    if (attr == 0 || !get_user64(attr + 8, &root) || !get_user64(attr + 16, &name)) {
        return STATUS_ACCESS_VIOLATION;
    }
    if (name == 0) return STATUS_OBJECT_NAME_INVALID;
    size_t pos = 0;
    if (root != 0) {
        /* Relativo a una carpeta abierta: se antepone su nombre NT. */
        struct nt_file *dir = (struct nt_file *)nt_handle_get(process_current(), root, NT_FILE);
        if (dir == NULL) return STATUS_INVALID_HANDLE;
        size_t n = str_len(dir->nt_path);
        if (n + 2 >= size) return STATUS_OBJECT_NAME_INVALID;
        memcpy(out, dir->nt_path, n);
        pos = n;
        if (pos == 0 || out[pos - 1] != '\\') out[pos++] = '\\';
    }
    size_t len;
    if (!nt_get_ustring(name, out + pos, size - pos, &len)) return STATUS_ACCESS_VIOLATION;
    if (pos + len + 1 >= size) return STATUS_OBJECT_NAME_INVALID;
    return STATUS_SUCCESS;
}

void nt_set_iosb(uint64_t iosb, ntstatus status, uint64_t info) {
    if (iosb == 0) return;
    put_user64(iosb, status);
    put_user64(iosb + 8, info);
}

ntstatus nt_put_unicode_result(const uint16_t *text, uint64_t buf, uint64_t len, uint64_t ret_len,
                               bool ret_len64) {
    size_t n = 0;
    while (text[n] != 0) n++;
    uint64_t need = 16 + (n + 1) * 2;
    if (!ret_len64) len = (uint32_t)len; /* ULONG: los bits altos pueden traer basura. */
    if (ret_len != 0) {
        if (ret_len64) put_user64(ret_len, need); else put_user32(ret_len, (uint32_t)need);
    }
    if (len < need) return len < 16 ? STATUS_INFO_LENGTH_MISMATCH : STATUS_BUFFER_OVERFLOW;
    uint16_t lens[4] = { (uint16_t)(n * 2), (uint16_t)((n + 1) * 2), 0, 0 };
    if (!copy_to_user(buf, lens, 8) || !put_user64(buf + 8, buf + 16)
        || !copy_to_user(buf + 16, text, (n + 1) * 2)) {
        return STATUS_ACCESS_VIOLATION;
    }
    return STATUS_SUCCESS;
}

/* --- Rutas: C:\ es la raíz de MONE y C:\windows\system32 es /sistema --- */

enum nt_path_kind nt_path_to_mone(const char *nt, char *out, size_t size) {
    const char *s = nt;
    if (starts_ci(s, "\\??\\")) s += 4;
    else if (starts_ci(s, "\\DosDevices\\")) s += 12;
    else if (starts_ci(s, "\\GLOBAL??\\")) s += 10;
    else if (starts_ci(s, "\\Device\\ConDrv")) return NT_PATH_CONSOLE;
    else if (starts_ci(s, "\\Device\\Null") && s[12] == '\0') return NT_PATH_NULL;
    else return NT_PATH_INVALID;
    if (starts_ci(s, "CONIN$") || starts_ci(s, "CONOUT$") || starts_ci(s, "CON")) {
        if (s[3] == '\0' || s[6] == '\0' || s[7] == '\0') return NT_PATH_CONSOLE;
    }
    if (starts_ci(s, "NUL") && s[3] == '\0') return NT_PATH_NULL;
    if (lower(s[0]) != 'c' || s[1] != ':' || (s[2] != '\\' && s[2] != '\0')) return NT_PATH_INVALID;
    s += 2;
    size_t pos = 0;
    const char *rest = s;
    if (starts_ci(s, "\\windows\\system32") && (s[17] == '\\' || s[17] == '\0')) {
        rest = s + 17;
        memcpy(out, "/sistema", 8);
        pos = 8;
    } else if (starts_ci(s, "\\windows") && (s[8] == '\\' || s[8] == '\0')) {
        rest = s + 8;
        memcpy(out, "/sistema", 8);
        pos = 8;
    }
    for (; *rest != '\0'; rest++) {
        if (pos + 2 >= size) return NT_PATH_INVALID;
        char c = *rest == '\\' ? '/' : *rest;
        if (c == '/' && pos > 0 && out[pos - 1] == '/') continue;
        out[pos++] = c;
    }
    while (pos > 1 && out[pos - 1] == '/') pos--;
    if (pos == 0) out[pos++] = '/';
    out[pos] = '\0';
    return NT_PATH_FILE;
}

void nt_mone_to_dos(const char *mone, uint16_t *out, size_t count) {
    const char *prefix = "C:";
    const char *s = mone;
    if (starts_ci(s, "/sistema") && (s[8] == '/' || s[8] == '\0')) {
        prefix = "C:\\windows\\system32";
        s += 8;
    }
    size_t pos = 0;
    for (const char *c = prefix; *c != '\0' && pos + 1 < count; c++) out[pos++] = (uint16_t)*c;
    if (*s == '\0' && pos + 1 < count) out[pos++] = '\\';
    while (*s != '\0' && pos + 2 < count) {
        uint32_t cp = utf8_next(&s);
        if (cp == '/') cp = '\\';
        if (cp >= 0x10000) {
            cp -= 0x10000;
            out[pos++] = (uint16_t)(0xd800 | (cp >> 10));
            out[pos++] = (uint16_t)(0xdc00 | (cp & 0x3ff));
        } else {
            out[pos++] = (uint16_t)cp;
        }
    }
    out[pos] = 0;
}

/* --- Caché de archivos del sistema --- */

struct cached_file {
    char path[128];
    uint8_t *data;
    size_t size;
    struct cached_file *next;
};

static struct cached_file *cache;

bool nt_cache_file(const char *path, const uint8_t **data, size_t *size) {
    for (struct cached_file *c = cache; c != NULL; c = c->next) {
        if (name_equal(c->path, path, str_len(path)) && str_len(c->path) == str_len(path)) {
            *data = c->data;
            *size = c->size;
            return true;
        }
    }
    if (str_len(path) >= sizeof(cache->path)) return false;
    void *buf;
    size_t n;
    if (!vfs_read_all(path, &buf, &n)) return false;
    struct cached_file *c = kzalloc(sizeof(*c));
    if (c == NULL) {
        kfree(buf);
        return false;
    }
    memcpy(c->path, path, str_len(path) + 1);
    c->data = buf;
    c->size = n;
    c->next = cache;
    cache = c;
    *data = c->data;
    *size = c->size;
    return true;
}

/* --- Reparto de las llamadas --- */

static const struct {
    const char *name;
    uint8_t nargs;
} table[] = {
#define NT_SYSCALL(id, name, bytes) [id] = { #name, (bytes) / 8 },
#include "nt_syscalls.def"
#undef NT_SYSCALL
};

#define NT_COUNT (sizeof(table) / sizeof(table[0]))

static const struct {
    const char *name;
    nt_handler fn;
} impls[] = {
#define NT_IMPL(name) { #name, nt_##name },
#include "nt_impl.def"
#undef NT_IMPL
};

static nt_handler handlers[NT_COUNT];
static bool warned[NT_COUNT];
static bool table_ready;

static bool same(const char *a, const char *b) {
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static void init_table(void) {
    for (size_t i = 0; i < sizeof(impls) / sizeof(impls[0]); i++) {
        bool found = false;
        for (size_t n = 0; n < NT_COUNT; n++) {
            if (table[n].name != NULL && same(table[n].name, impls[i].name)) {
                handlers[n] = impls[i].fn;
                found = true;
            }
        }
        if (!found) kprintf("NT: %s no esta en la tabla de llamadas de Wine\n", impls[i].name);
    }
    table_ready = true;
}

bool nt_trace;

/* Llamadas "unix" de la ntdll de Wine: en Linux van a la parte de Wine que
 * corre fuera de Windows; en MONE las atiende el kernel. */
#define UNIX_WINE_DBG_WRITE      2
#define UNIX_UNWIND_BUILTIN_DLL  1
#define UNIX_SYSTEM_TIME_PRECISE 7

/* Busca needle en hay; devuelve la posición siguiente o NULL. */
static const char *after(const char *hay, const char *needle) {
    for (; *hay != '\0'; hay++) {
        size_t i = 0;
        while (needle[i] != '\0' && hay[i] == needle[i]) i++;
        if (needle[i] == '\0') return hay + i;
    }
    return NULL;
}

/* Copia de s hasta el carácter stop (sin incluirlo). */
static void copy_until(char *out, size_t size, const char *s, char stop) {
    size_t n = 0;
    while (s[n] != '\0' && s[n] != stop && n + 1 < size) {
        out[n] = s[n];
        n++;
    }
    out[n] = '\0';
}

/* Los mensajes de Wine van al puerto serie (para quien desarrolla); los dos
 * que más le importan a quien usa MONE se traducen y se muestran. */
static void wine_message(const char *msg) {
    if (nt_trace) kprintf("%s", msg); else serial_write(msg);
    const char *p;
    char a[96], b[96];
    if ((p = after(msg, "to unimplemented function ")) != NULL) {
        /* "wine: Call from X to unimplemented function dll.funcion, aborting" */
        copy_until(a, sizeof(a), p, ',');
        size_t dot = 0, last = 0;
        for (; a[dot] != '\0'; dot++) {
            if (a[dot] == '.') last = dot;
        }
        if (last != 0) {
            a[last] = '\0';
            kprintf("MONE: el programa uso %s de %s, que MONE todavia no tiene.\n", a + last + 1, a);
        } else {
            kprintf("MONE: el programa uso %s, que MONE todavia no tiene.\n", a);
        }
    } else if ((p = after(msg, "Library ")) != NULL && after(msg, "(which is needed by") != NULL) {
        copy_until(a, sizeof(a), p, ' ');
        const char *q = after(msg, "(which is needed by ");
        copy_until(b, sizeof(b), q != NULL ? q : "", ')');
        kprintf("MONE: falta %s, que necesita %s.\n", a, b);
    }
}

static ntstatus unix_call(uint64_t code, uint64_t args) {
    switch (code) {
    case UNIX_WINE_DBG_WRITE: {
        /* Mensajes de depuración de Wine ("err:...", "fixme:..."). */
        uint64_t str;
        uint32_t len;
        if (!get_user64(args, &str) || !get_user32(args + 8, &len)) return STATUS_ACCESS_VIOLATION;
        char buf[512];
        uint32_t n = len < sizeof(buf) - 1 ? len : sizeof(buf) - 1;
        if (!copy_from_user(buf, str, n)) return STATUS_ACCESS_VIOLATION;
        buf[n] = '\0';
        wine_message(buf);
        return len;
    }
    case UNIX_SYSTEM_TIME_PRECISE:
        return put_user64(args, nt_system_time()) ? STATUS_SUCCESS : STATUS_ACCESS_VIOLATION;
    case UNIX_UNWIND_BUILTIN_DLL:
        return STATUS_UNSUCCESSFUL;
    default:
        if (code >= MUI_FIRST && code <= MUI_LAST) return (ntstatus)desktop_ui_call((uint32_t)code, args);
        if (code >= MNET_FIRST && code <= MNET_LAST) return net_socket_call((uint32_t)code, args);
        return STATUS_NOT_SUPPORTED;
    }
}

void nt_lock(struct process *p) {
    struct thread *self = thread_current();
    for (;;) {
        uint64_t flags;
        __asm__ volatile ("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
        bool got = p->nt_owner == NULL;
        if (got) p->nt_owner = self;
        if (flags & 0x200) __asm__ volatile ("sti");
        if (got) return;
        thread_yield();
    }
}

void nt_unlock(struct process *p) {
    if (p->nt_owner == thread_current()) p->nt_owner = NULL;
}

void nt_sleep_ms(uint64_t ms) {
    struct process *p = process_current();
    bool held = p->nt_owner == thread_current();
    if (held) nt_unlock(p);
    thread_sleep_ms(ms);
    if (held) nt_lock(p);
}

void nt_yield(void) {
    struct process *p = process_current();
    bool held = p->nt_owner == thread_current();
    if (held) nt_unlock(p);
    thread_yield();
    if (held) nt_lock(p);
}

void nt_syscall(struct interrupt_frame *f) {
    if (!table_ready) init_table();
    uint64_t num = f->rax;
    if (num == NT_UNIX_CALL) {
        f->rax = unix_call(f->rdx, f->r8);
        return;
    }
    if (num >= NT_COUNT || table[num].name == NULL) {
        f->rax = STATUS_INVALID_SYSTEM_SERVICE;
        return;
    }
    uint64_t a[17];
    unsigned nargs = table[num].nargs;
    if (nargs > 17) nargs = 17;
    a[0] = f->r10;
    a[1] = f->rdx;
    a[2] = f->r8;
    a[3] = f->r9;
    for (unsigned i = 4; i < 17; i++) a[i] = 0;
    for (unsigned i = 4; i < nargs; i++) {
        if (!get_user64(f->rsp + 0x28 + (i - 4) * 8, &a[i])) {
            f->rax = STATUS_ACCESS_VIOLATION;
            return;
        }
    }
    if (handlers[num] == NULL) {
        if (!warned[num]) {
            warned[num] = true;
            kprintf("MONE: el programa uso %s, que todavia no existe en MONE\n", table[num].name);
        }
        f->rax = STATUS_NOT_IMPLEMENTED;
        return;
    }
    /* Una llamada a la vez por proceso: así un hilo no puede cerrar un handle
     * mientras otro hilo del mismo programa usa su objeto. Se suelta al
     * dormir (nt_sleep_ms) y al terminar el hilo. */
    struct process *p = process_current();
    nt_lock(p);
    ntstatus st = handlers[num](f, a);
    nt_unlock(p);
    if (nt_trace) {
        kprintf("[nt] %s(%lx, %lx, %lx, %lx) = %x\n", table[num].name, a[0], a[1], a[2], a[3], st);
    }
    if (st != NT_FRAME_SET) f->rax = st;
}
