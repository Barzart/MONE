/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Archivos para los programas de Windows: NtCreateFile, NtReadFile,
 * NtWriteFile... sobre el sistema de archivos de MONE, y la consola. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "console.h"
#include "heap.h"
#include "keyboard.h"
#include "nt.h"
#include "ntsection.h"
#include "process.h"
#include "sched.h"
#include "usercopy.h"
#include "utf8.h"
#include "vfs.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

#define NAME_MAX_BYTES 512
#define CHUNK (64 * 1024)

/* Acceso pedido. */
#define GENERIC_READ      0x80000000u
#define GENERIC_WRITE     0x40000000u
#define GENERIC_EXECUTE   0x20000000u
#define GENERIC_ALL       0x10000000u
#define MAXIMUM_ALLOWED   0x02000000u
#define FILE_READ_DATA    0x0001u
#define FILE_WRITE_DATA   0x0002u
#define FILE_APPEND_DATA  0x0004u
#define FILE_EXECUTE      0x0020u

/* Opciones y disposición. */
#define FILE_DIRECTORY_FILE     0x00000001u
#define FILE_NON_DIRECTORY_FILE 0x00000040u
#define FILE_DELETE_ON_CLOSE    0x00001000u

enum { FILE_SUPERSEDE, FILE_OPEN, FILE_CREATE, FILE_OPEN_IF, FILE_OVERWRITE, FILE_OVERWRITE_IF };
enum { FILE_SUPERSEDED, FILE_OPENED, FILE_CREATED, FILE_OVERWRITTEN, FILE_EXISTS, FILE_DOES_NOT_EXIST };

#define FILE_ATTRIBUTE_READONLY  0x01u
#define FILE_ATTRIBUTE_DIRECTORY 0x10u
#define FILE_ATTRIBUTE_ARCHIVE   0x20u
#define FILE_ATTRIBUTE_NORMAL    0x80u

#define FILE_DEVICE_DISK    0x07u
#define FILE_DEVICE_NULL    0x15u
#define FILE_DEVICE_CONSOLE 0x50u

static size_t str_len(const char *s) {
    size_t n = 0;
    while (s[n] != '\0') n++;
    return n;
}

static void str_copy(char *dst, const char *src, size_t size) {
    size_t i = 0;
    for (; src[i] != '\0' && i + 1 < size; i++) dst[i] = src[i];
    dst[i] = '\0';
}

static ntstatus vfs_status(int err) {
    switch (err) {
    case FAT_ERR_NOT_FOUND: return STATUS_OBJECT_NAME_NOT_FOUND;
    case FAT_ERR_EXISTS:    return STATUS_OBJECT_NAME_COLLISION;
    case FAT_ERR_NOT_DIR:   return STATUS_OBJECT_PATH_NOT_FOUND;
    case FAT_ERR_IS_DIR:    return STATUS_FILE_IS_A_DIRECTORY;
    case FAT_ERR_NOT_EMPTY: return STATUS_DIRECTORY_NOT_EMPTY;
    case FAT_ERR_FULL:      return STATUS_DISK_FULL;
    case FAT_ERR_BAD_NAME:  return STATUS_OBJECT_NAME_INVALID;
    case FAT_ERR_READ_ONLY: return STATUS_ACCESS_DENIED;
    case FAT_ERR_PROTECTED: return STATUS_ACCESS_DENIED;
    case FAT_ERR_DENIED:    return STATUS_ACCESS_DENIED;
    case FAT_ERR_INVALID:   return STATUS_INVALID_PARAMETER;
    default:                return STATUS_UNSUCCESSFUL;
    }
}

/* --- Consola --- */

void nt_console_write(const char *s, size_t n) {
    uint64_t flags = console_lock();
    for (size_t i = 0; i < n; i++) console_putc(s[i]);
    console_unlock(flags);
}

/* Línea de teclado pendiente (lo que sobró de una lectura anterior). */
static char line_buf[512];
static size_t line_len, line_pos;

/* Lee una línea con eco, como la consola de Windows en modo "cocido". */
static void read_line(void) {
    line_len = 0;
    line_pos = 0;
    for (;;) {
        char c = keyboard_read_char();
        if (c == 0) {
            if (thread_current()->kill_pending) return; /* Terminan el programa. */
            nt_sleep_ms(10);
            continue;
        }
        if (c == '\b') {
            if (line_len > 0) {
                /* Borrar también los bytes de continuación UTF-8. */
                do line_len--; while (line_len > 0 && (line_buf[line_len] & 0xc0) == 0x80);
                nt_console_write("\b \b", 3);
            }
            continue;
        }
        if (c == '\n' || c == '\r') {
            nt_console_write("\n", 1);
            line_buf[line_len++] = '\r';
            line_buf[line_len++] = '\n';
            return;
        }
        if (line_len + 3 < sizeof(line_buf)) {
            line_buf[line_len++] = c;
            nt_console_write(&c, 1);
        }
    }
}

static size_t console_read(char *out, size_t len) {
    if (line_pos >= line_len) read_line();
    size_t n = line_len - line_pos < len ? line_len - line_pos : len;
    memcpy(out, line_buf + line_pos, n);
    line_pos += n;
    return n;
}

static void file_destroy(struct ntobj *o) {
    struct nt_file *f = (struct nt_file *)o;
    if (f->vf != NULL) vfs_close(f->vf);
    if (f->delete_on_close && f->path[0] != '\0') vfs_remove(f->path);
    kfree(f);
}

static struct nt_file *file_new(enum nt_file_kind kind) {
    struct nt_file *f = kzalloc(sizeof(*f));
    if (f == NULL) return NULL;
    ntobj_init(&f->obj, NT_FILE, file_destroy);
    f->kind = kind;
    if (kind == NT_FILE_CONSOLE_IN) f->console_mode = 0x1f7; /* Eco, línea, procesada... */
    if (kind == NT_FILE_CONSOLE_OUT) f->console_mode = 0x3;   /* Salida procesada, ajuste de línea. */
    return f;
}

struct nt_file *nt_console_open(bool input) {
    struct nt_file *f = file_new(input ? NT_FILE_CONSOLE_IN : NT_FILE_CONSOLE_OUT);
    if (f != NULL) str_copy(f->nt_path, input ? "\\Device\\ConDrv\\Input" : "\\Device\\ConDrv\\Output",
                            sizeof(f->nt_path));
    return f;
}

/* --- Abrir y crear --- */

static ntstatus create_file(uint64_t out, uint32_t access, uint64_t attr, uint64_t iosb,
                            uint32_t disposition, uint32_t options) {
    struct process *p = process_current();
    char *name = kmalloc(NAME_MAX_BYTES);
    char *path = kmalloc(256);
    if (name == NULL || path == NULL) {
        kfree(name);
        kfree(path);
        return STATUS_NO_MEMORY;
    }
    ntstatus st = nt_get_object_name(attr, name, NAME_MAX_BYTES);
    struct nt_file *f = NULL;
    uint64_t info = FILE_OPENED;
    if (st != STATUS_SUCCESS) goto out;
    enum nt_path_kind kind = nt_path_to_mone(name, path, 256);
    if (kind == NT_PATH_CONSOLE) {
        bool input = false;
        for (size_t i = 0; name[i] != '\0'; i++) {
            if ((name[i] == 'I' || name[i] == 'i') && (name[i + 1] == 'n' || name[i + 1] == 'N')) input = true;
        }
        f = nt_console_open(input);
        if (f == NULL) st = STATUS_NO_MEMORY;
        goto out;
    }
    if (kind == NT_PATH_NULL) {
        f = file_new(NT_FILE_NULL);
        if (f == NULL) st = STATUS_NO_MEMORY;
        goto out;
    }
    if (kind != NT_PATH_FILE) {
        st = STATUS_OBJECT_PATH_NOT_FOUND;
        goto out;
    }
    struct vfs_entry e;
    bool exists = vfs_stat(path, &e);
    bool is_dir = exists && e.is_dir;
    if (exists && disposition == FILE_CREATE) {
        st = STATUS_OBJECT_NAME_COLLISION;
        goto out;
    }
    if (is_dir && (options & FILE_NON_DIRECTORY_FILE)) {
        st = STATUS_FILE_IS_A_DIRECTORY;
        goto out;
    }
    if (exists && !is_dir && (options & FILE_DIRECTORY_FILE)) {
        st = STATUS_NOT_A_DIRECTORY;
        goto out;
    }
    if (!exists && (disposition == FILE_OPEN || disposition == FILE_OVERWRITE)) {
        st = STATUS_OBJECT_NAME_NOT_FOUND;
        goto out;
    }
    if (!exists && (options & FILE_DIRECTORY_FILE)) {
        int err = vfs_mkdir(path);
        if (err < 0) {
            st = vfs_status(err);
            goto out;
        }
        exists = is_dir = true;
        info = FILE_CREATED;
    }
    f = file_new(is_dir ? NT_FILE_DIR : NT_FILE_DISK);
    if (f == NULL) {
        st = STATUS_NO_MEMORY;
        goto out;
    }
    str_copy(f->path, path, sizeof(f->path));
    if (!is_dir) {
        bool want_read = (access & (GENERIC_READ | GENERIC_EXECUTE | GENERIC_ALL | MAXIMUM_ALLOWED
                                    | FILE_READ_DATA | FILE_EXECUTE)) != 0;
        bool want_write = (access & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA | FILE_APPEND_DATA)) != 0;
        bool truncate = exists && (disposition == FILE_SUPERSEDE || disposition == FILE_OVERWRITE
                                   || disposition == FILE_OVERWRITE_IF);
        if (!exists) info = FILE_CREATED;
        else if (truncate) info = disposition == FILE_SUPERSEDE ? FILE_SUPERSEDED : FILE_OVERWRITTEN;
        if (want_read || want_write || !exists || truncate) {
            int flags = (want_read ? VFS_READ : 0) | (want_write || !exists || truncate ? VFS_WRITE : 0)
                      | (!exists ? VFS_CREATE : 0) | (truncate ? VFS_TRUNCATE : 0);
            int err = 0;
            f->vf = vfs_open(path, flags, &err);
            if (f->vf == NULL && (access & MAXIMUM_ALLOWED) && (flags & VFS_WRITE) && exists && !truncate) {
                f->vf = vfs_open(path, VFS_READ, &err); /* Disco de solo lectura: basta con leer. */
            }
            if (f->vf == NULL) {
                st = vfs_status(err);
                goto out;
            }
        }
    }
    if ((options & FILE_DELETE_ON_CLOSE) && vfs_access(path, true) != 0) {
        st = STATUS_ACCESS_DENIED;
        goto out;
    }
    if (options & FILE_DELETE_ON_CLOSE) f->delete_on_close = true;
out:
    if (f != NULL && st == STATUS_SUCCESS) {
        str_copy(f->nt_path, name, sizeof(f->nt_path));
        f->access = access;
        f->options = options;
        st = nt_return_handle(p, &f->obj, out);
    }
    if (f != NULL) ntobj_unref(&f->obj);
    nt_set_iosb(iosb, st, st == STATUS_SUCCESS ? info : 0);
    kfree(name);
    kfree(path);
    return st;
}

/* NtCreateFile(*handle, access, attr, iosb, alloc_size, attributes, share, disposition, options, ea, ea_len) */
ntstatus nt_NtCreateFile(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    if ((uint32_t)a[7] > FILE_OVERWRITE_IF) return STATUS_INVALID_PARAMETER;
    return create_file(a[0], (uint32_t)a[1], a[2], a[3], (uint32_t)a[7], (uint32_t)a[8]);
}

/* NtOpenFile(*handle, access, attr, iosb, share, options) */
ntstatus nt_NtOpenFile(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    return create_file(a[0], (uint32_t)a[1], a[2], a[3], FILE_OPEN, (uint32_t)a[5]);
}

static struct nt_file *get_file(uint64_t handle) {
    return (struct nt_file *)nt_handle_get(process_current(), handle, NT_FILE);
}

/* Cambia la posición si el programa pasó un desplazamiento. */
static bool apply_offset(struct nt_file *f, uint64_t offset_ptr, bool write) {
    if (offset_ptr == 0 || f->vf == NULL) return true;
    uint64_t off;
    if (!get_user64(offset_ptr, &off)) return false;
    if (off == 0xfffffffffffffffeull) return true;          /* FILE_USE_FILE_POINTER_POSITION */
    if (off == 0xffffffffffffffffull && write) {            /* FILE_WRITE_TO_END_OF_FILE */
        vfs_seek(f->vf, 0, 2);
        return true;
    }
    vfs_seek(f->vf, (int64_t)off, 0);
    return true;
}

static void signal_event(uint64_t event) {
    if (event != 0) nt_event_set(process_current(), event);
}

/* NtReadFile(handle, event, apc, apc_ctx, iosb, buffer, length, *offset, key) */
ntstatus nt_NtReadFile(struct interrupt_frame *fr, const uint64_t *a) {
    (void)fr;
    struct nt_file *f = get_file(a[0]);
    if (f == NULL) return STATUS_INVALID_HANDLE;
    uint64_t buf = a[5], len = (uint32_t)a[6], done = 0;
    ntstatus st = STATUS_SUCCESS;
    if (!user_range_ok(buf, len)) return STATUS_ACCESS_VIOLATION;
    if (f->kind == NT_FILE_CONSOLE_IN) {
        char tmp[512];
        size_t n = console_read(tmp, len < sizeof(tmp) ? len : sizeof(tmp));
        if (!copy_to_user(buf, tmp, n)) return STATUS_ACCESS_VIOLATION;
        done = n;
    } else if (f->kind == NT_FILE_NULL) {
        st = STATUS_END_OF_FILE;
    } else if (f->kind != NT_FILE_DISK || f->vf == NULL) {
        return f->kind == NT_FILE_DIR ? STATUS_INVALID_DEVICE_REQUEST : STATUS_ACCESS_DENIED;
    } else {
        if (!apply_offset(f, a[7], false)) return STATUS_ACCESS_VIOLATION;
        uint8_t *tmp = kmalloc(CHUNK);
        if (tmp == NULL) return STATUS_NO_MEMORY;
        while (done < len) {
            uint64_t want = len - done < CHUNK ? len - done : CHUNK;
            int64_t n = vfs_read(f->vf, tmp, want);
            if (n < 0) {
                st = vfs_status((int)n);
                break;
            }
            if (n == 0) break;
            if (!copy_to_user(buf + done, tmp, (size_t)n)) {
                st = STATUS_ACCESS_VIOLATION;
                break;
            }
            done += (uint64_t)n;
            if ((uint64_t)n < want) break;
        }
        kfree(tmp);
        if (st == STATUS_SUCCESS && done == 0 && len != 0) st = STATUS_END_OF_FILE;
    }
    nt_set_iosb(a[4], st, done);
    signal_event(a[1]);
    return st;
}

/* NtWriteFile(handle, event, apc, apc_ctx, iosb, buffer, length, *offset, key) */
ntstatus nt_NtWriteFile(struct interrupt_frame *fr, const uint64_t *a) {
    (void)fr;
    struct nt_file *f = get_file(a[0]);
    if (f == NULL) return STATUS_INVALID_HANDLE;
    uint64_t buf = a[5], len = (uint32_t)a[6], done = 0;
    ntstatus st = STATUS_SUCCESS;
    if (!user_range_ok(buf, len)) return STATUS_ACCESS_VIOLATION;
    if (f->kind == NT_FILE_DIR || f->kind == NT_FILE_CONSOLE_IN) return STATUS_INVALID_DEVICE_REQUEST;
    if (f->kind == NT_FILE_DISK && f->vf == NULL) return STATUS_ACCESS_DENIED;
    if (f->kind == NT_FILE_DISK && !apply_offset(f, a[7], true)) return STATUS_ACCESS_VIOLATION;
    uint8_t *tmp = kmalloc(CHUNK);
    if (tmp == NULL) return STATUS_NO_MEMORY;
    while (done < len) {
        uint64_t n = len - done < CHUNK ? len - done : CHUNK;
        if (!copy_from_user(tmp, buf + done, n)) {
            st = STATUS_ACCESS_VIOLATION;
            break;
        }
        if (f->kind == NT_FILE_CONSOLE_OUT) {
            nt_console_write((const char *)tmp, n);
        } else if (f->kind == NT_FILE_DISK) {
            int64_t w = vfs_write(f->vf, tmp, n);
            if (w < 0) {
                st = vfs_status((int)w);
                break;
            }
            if ((uint64_t)w < n) {
                done += (uint64_t)w;
                st = STATUS_DISK_FULL;
                break;
            }
        }
        done += n;
    }
    kfree(tmp);
    nt_set_iosb(a[4], st, done);
    signal_event(a[1]);
    return st;
}

/* NtFlushBuffersFile(handle, iosb): las escrituras ya van al disco. */
ntstatus nt_NtFlushBuffersFile(struct interrupt_frame *fr, const uint64_t *a) {
    (void)fr;
    if (get_file(a[0]) == NULL) return STATUS_INVALID_HANDLE;
    nt_set_iosb(a[1], STATUS_SUCCESS, 0);
    return STATUS_SUCCESS;
}

ntstatus nt_NtFlushBuffersFileEx(struct interrupt_frame *fr, const uint64_t *a) {
    uint64_t b[2] = { a[0], a[4] };
    return nt_NtFlushBuffersFile(fr, b);
}

/* NtCancelIoFile: todo es síncrono, no hay nada que cancelar. */
ntstatus nt_NtCancelIoFile(struct interrupt_frame *fr, const uint64_t *a) {
    (void)fr;
    nt_set_iosb(a[1], STATUS_SUCCESS, 0);
    return STATUS_SUCCESS;
}

/* --- Consola: las peticiones (IOCTL) que usa kernelbase --- */

#define CONDRV(func, access) ((0x50u << 16) | ((access) << 14) | ((func) << 2))

static ntstatus put_out(uint64_t out, uint64_t out_len, const void *data, size_t n, uint64_t *info) {
    if (out_len < n) return STATUS_BUFFER_TOO_SMALL;
    if (!copy_to_user(out, data, n)) return STATUS_ACCESS_VIOLATION;
    *info = n;
    return STATUS_SUCCESS;
}

static ntstatus console_ioctl(struct nt_file *f, uint32_t code, uint64_t in, uint64_t in_len,
                              uint64_t out, uint64_t out_len, uint64_t *info) {
    switch (code) {
    case CONDRV(0, 1): /* GET_MODE */
        return put_out(out, out_len, &f->console_mode, 4, info);
    case CONDRV(1, 2): /* SET_MODE */
        if (in_len < 4 || !get_user32(in, &f->console_mode)) return STATUS_INVALID_PARAMETER;
        return STATUS_SUCCESS;
    case CONDRV(10, 1): /* READ_CONSOLE: texto UTF-16 */
    case CONDRV(24, 1): /* READ_CONSOLE_CONTROL: igual, con el estado de las teclas
                         * de control (4 bytes) delante; sin autocompletar aún. */
    case CONDRV(11, 1): { /* READ_FILE: bytes */
        if (f->kind != NT_FILE_CONSOLE_IN) return STATUS_INVALID_HANDLE;
        char tmp[256];
        bool wide = code != CONDRV(11, 1);
        size_t head = code == CONDRV(24, 1) ? 4 : 0;
        if (out_len < head) return STATUS_BUFFER_TOO_SMALL;
        out_len -= head;
        size_t max = wide ? out_len / 2 : out_len;
        size_t n = console_read(tmp, max < sizeof(tmp) ? max : sizeof(tmp));
        if (!wide) return put_out(out, out_len, tmp, n, info);
        uint16_t w[2 + 256];
        size_t count = head / 2;
        w[0] = w[1] = 0;
        const char *s = tmp, *end = tmp + n;
        while (s < end && count < 2 + 256) {
            uint32_t cp = utf8_next(&s);
            w[count++] = cp > 0xffff ? 0xfffd : (uint16_t)cp;
        }
        return put_out(out, out_len + head, w, count * 2, info);
    }
    case CONDRV(30, 2): { /* WRITE_CONSOLE: texto UTF-16 */
        uint16_t w[128];
        char u[128 * 3 + 1];
        for (uint64_t done = 0; done < in_len / 2;) {
            size_t n = in_len / 2 - done < 128 ? in_len / 2 - done : 128;
            if (!copy_from_user(w, in + done * 2, n * 2)) return STATUS_ACCESS_VIOLATION;
            utf16_to_utf8(w, n, u, sizeof(u));
            nt_console_write(u, str_len(u));
            done += n;
        }
        *info = 0;
        return STATUS_SUCCESS;
    }
    case CONDRV(31, 2): { /* WRITE_FILE: bytes */
        char tmp[256];
        for (uint64_t done = 0; done < in_len;) {
            size_t n = in_len - done < sizeof(tmp) ? in_len - done : sizeof(tmp);
            if (!copy_from_user(tmp, in + done, n)) return STATUS_ACCESS_VIOLATION;
            nt_console_write(tmp, n);
            done += n;
        }
        *info = 0;
        return STATUS_SUCCESS;
    }
    case CONDRV(15, 1): { /* GET_INPUT_INFO: páginas de códigos (UTF-8) */
        uint32_t cps[2] = { 65001, 65001 };
        return put_out(out, out_len, cps, sizeof(cps), info);
    }
    case CONDRV(34, 1): { /* GET_OUTPUT_INFO */
        uint8_t o[36 + 64];
        memset(o, 0, sizeof(o));
        int16_t v[18] = { 25, 1, 0, 0, 100, 37, 7, 0xf5, 0, 0, 99, 36, 100, 37, 8, 16, 400, 0 };
        memcpy(o, v, sizeof(v));
        static const uint32_t colors[16] = {
            0x000000, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080, 0xc0c0c0,
            0x808080, 0xff0000, 0x00ff00, 0xffff00, 0x0000ff, 0xff00ff, 0x00ffff, 0xffffff,
        };
        memcpy(o + 36, colors, sizeof(colors));
        return put_out(out, out_len, o, sizeof(o), info);
    }
    case CONDRV(16, 2): /* SET_INPUT_INFO */
    case CONDRV(35, 2): /* SET_OUTPUT_INFO */
    case CONDRV(20, 0): /* BEEP */
    case CONDRV(21, 0): /* FLUSH */
    case CONDRV(51, 0): /* BIND_PID */
        *info = 0;
        return STATUS_SUCCESS;
    default:
        kprintf("MONE: peticion de consola %x no soportada\n", code);
        return STATUS_NOT_SUPPORTED;
    }
}

/* NtDeviceIoControlFile(handle, event, apc, apc_ctx, iosb, code, in, in_len, out, out_len) */
ntstatus nt_NtDeviceIoControlFile(struct interrupt_frame *fr, const uint64_t *a) {
    (void)fr;
    struct nt_file *f = get_file(a[0]);
    if (f == NULL) return STATUS_INVALID_HANDLE;
    if (f->kind != NT_FILE_CONSOLE_IN && f->kind != NT_FILE_CONSOLE_OUT) return STATUS_INVALID_DEVICE_REQUEST;
    uint64_t info = 0;
    /* Los largos son ULONG: en la pila traen basura en la parte alta. */
    ntstatus st = console_ioctl(f, (uint32_t)a[5], a[6], (uint32_t)a[7], a[8], (uint32_t)a[9], &info);
    nt_set_iosb(a[4], st, info);
    signal_event(a[1]);
    return st;
}

/* NtFsControlFile: ninguna petición de sistema de archivos todavía. */
ntstatus nt_NtFsControlFile(struct interrupt_frame *fr, const uint64_t *a) {
    (void)fr;
    if (get_file(a[0]) == NULL) return STATUS_INVALID_HANDLE;
    return STATUS_INVALID_DEVICE_REQUEST;
}

/* --- Información de archivos --- */

static void put32(uint8_t *b, uint32_t v) { memcpy(b, &v, 4); }
static void put64(uint8_t *b, uint64_t v) { memcpy(b, &v, 8); }

struct file_facts {
    bool is_dir;
    uint64_t size;
    uint32_t attrs;
    uint32_t device;
};

static bool facts_of(struct nt_file *f, struct file_facts *x) {
    memset(x, 0, sizeof(*x));
    switch (f->kind) {
    case NT_FILE_CONSOLE_IN:
    case NT_FILE_CONSOLE_OUT:
        x->device = FILE_DEVICE_CONSOLE;
        x->attrs = FILE_ATTRIBUTE_NORMAL;
        return true;
    case NT_FILE_NULL:
        x->device = FILE_DEVICE_NULL;
        x->attrs = FILE_ATTRIBUTE_NORMAL;
        return true;
    default:
        break;
    }
    x->device = FILE_DEVICE_DISK;
    if (f->vf != NULL) {
        x->size = vfs_size(f->vf);
        x->attrs = FILE_ATTRIBUTE_ARCHIVE;
        return true;
    }
    struct vfs_entry e;
    if (!vfs_stat(f->path, &e)) return false;
    x->is_dir = e.is_dir;
    x->size = e.is_dir ? 0 : e.size;
    x->attrs = e.is_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
    return true;
}

static void basic_info(uint8_t *b, const struct file_facts *x) {
    uint64_t t = nt_system_time();
    put64(b + 0x00, t);
    put64(b + 0x08, t);
    put64(b + 0x10, t);
    put64(b + 0x18, t);
    put32(b + 0x20, x->attrs);
    put32(b + 0x24, 0);
}

static void standard_info(uint8_t *b, const struct file_facts *x, bool delete_pending) {
    put64(b + 0x00, (x->size + 4095) & ~4095ull);
    put64(b + 0x08, x->size);
    put32(b + 0x10, 1);
    b[0x14] = delete_pending;
    b[0x15] = x->is_dir;
    b[0x16] = b[0x17] = 0;
}

static void network_info(uint8_t *b, const struct file_facts *x) {
    uint64_t t = nt_system_time();
    put64(b + 0x00, t);
    put64(b + 0x08, t);
    put64(b + 0x10, t);
    put64(b + 0x18, t);
    put64(b + 0x20, (x->size + 4095) & ~4095ull);
    put64(b + 0x28, x->size);
    put32(b + 0x30, x->attrs);
    put32(b + 0x34, 0);
}

/* Número del archivo (FileId): sale de su ruta, igual para cada vez que se
 * abre. Nunca la dirección del kernel, que ayudaría a un atacante. */
static uint64_t file_id(const struct nt_file *f) {
    uint64_t h = 0xcbf29ce484222325ull; /* FNV-1a */
    for (const char *c = f->path; *c != '\0'; c++) {
        char ch = *c >= 'A' && *c <= 'Z' ? (char)(*c + 32) : *c;
        h = (h ^ (uint8_t)ch) * 0x100000001b3ull;
    }
    return h & 0x7fffffffffffffffull;
}

/* Nombre sin unidad ("\windows\system32\x.dll"), UTF-16. */
static size_t file_name(struct nt_file *f, uint16_t *out, size_t count) {
    uint16_t full[300];
    nt_mone_to_dos(f->path[0] != '\0' ? f->path : "/", full, 300);
    size_t n = 0;
    for (size_t i = 2; full[i] != 0 && n + 1 < count; i++) out[n++] = full[i];
    out[n] = 0;
    return n;
}

/* NtQueryInformationFile(handle, iosb, buffer, length, class) */
ntstatus nt_NtQueryInformationFile(struct interrupt_frame *fr, const uint64_t *a) {
    (void)fr;
    struct nt_file *f = get_file(a[0]);
    if (f == NULL) return STATUS_INVALID_HANDLE;
    struct file_facts x;
    if (!facts_of(f, &x)) return STATUS_OBJECT_NAME_NOT_FOUND;
    uint8_t b[0x80 + 600];
    memset(b, 0, sizeof(b));
    size_t n;
    uint32_t cls = (uint32_t)a[4];
    switch (cls) {
    case 4:  /* FileBasicInformation */
        basic_info(b, &x);
        n = 0x28;
        break;
    case 5:  /* FileStandardInformation */
        standard_info(b, &x, f->delete_on_close);
        n = 0x18;
        break;
    case 6:  /* FileInternalInformation */
        put64(b, file_id(f));
        n = 8;
        break;
    case 68: /* FileStatInformation */
        put64(b, file_id(f));
        network_info(b + 8, &x);
        put32(b + 0x40, 1);        /* NumberOfLinks */
        put32(b + 0x44, f->access); /* EffectiveAccess */
        n = 0x48;
        break;
    case 7:  /* FileEaInformation */
        n = 4;
        break;
    case 8:  /* FileAccessInformation */
        put32(b, f->access);
        n = 4;
        break;
    case 14: /* FilePositionInformation */
        put64(b, f->vf != NULL ? (uint64_t)vfs_seek(f->vf, 0, 1) : 0);
        n = 8;
        break;
    case 16: /* FileModeInformation */
        put32(b, f->options & 0x3e);
        n = 4;
        break;
    case 9:  /* FileNameInformation */
    case 18: { /* FileAllInformation */
        size_t off = cls == 18 ? 0x64 : 0;
        if (cls == 18) {
            basic_info(b, &x);
            standard_info(b + 0x28, &x, f->delete_on_close);
            put64(b + 0x40, file_id(f));
            put32(b + 0x4c, f->access);
            put64(b + 0x50, f->vf != NULL ? (uint64_t)vfs_seek(f->vf, 0, 1) : 0);
            put32(b + 0x58, f->options & 0x3e);
        }
        uint16_t name[260];
        size_t len = file_name(f, name, 260);
        put32(b + off, (uint32_t)(len * 2));
        memcpy(b + off + 4, name, len * 2);
        n = off + 4 + len * 2;
        if (a[3] < off + 4) return STATUS_INFO_LENGTH_MISMATCH;
        if (a[3] < n) {
            if (!copy_to_user(a[2], b, a[3])) return STATUS_ACCESS_VIOLATION;
            nt_set_iosb(a[1], STATUS_BUFFER_OVERFLOW, a[3]);
            return STATUS_BUFFER_OVERFLOW;
        }
        break;
    }
    case 34: /* FileNetworkOpenInformation */
        network_info(b, &x);
        n = 0x38;
        break;
    case 35: /* FileAttributeTagInformation */
        put32(b, x.attrs);
        n = 8;
        break;
    default:
        kprintf("MONE: NtQueryInformationFile clase %u no soportada\n", cls);
        return STATUS_INVALID_INFO_CLASS;
    }
    if (a[3] < n) return STATUS_INFO_LENGTH_MISMATCH;
    if (!copy_to_user(a[2], b, n)) return STATUS_ACCESS_VIOLATION;
    nt_set_iosb(a[1], STATUS_SUCCESS, n);
    return STATUS_SUCCESS;
}

/* NtSetInformationFile(handle, iosb, buffer, length, class) */
ntstatus nt_NtSetInformationFile(struct interrupt_frame *fr, const uint64_t *a) {
    (void)fr;
    struct nt_file *f = get_file(a[0]);
    if (f == NULL) return STATUS_INVALID_HANDLE;
    uint32_t cls = (uint32_t)a[4];
    ntstatus st = STATUS_SUCCESS;
    switch (cls) {
    case 4:  /* FileBasicInformation: fechas y atributos, se ignoran. */
        break;
    case 13: { /* FileDispositionInformation */
        uint8_t del;
        if (a[3] < 1 || !copy_from_user(&del, a[2], 1)) return STATUS_ACCESS_VIOLATION;
        if (del != 0 && vfs_access(f->path, true) != 0) return STATUS_ACCESS_DENIED;
        f->delete_on_close = del != 0;
        break;
    }
    case 14: { /* FilePositionInformation */
        uint64_t pos;
        if (a[3] < 8 || !get_user64(a[2], &pos)) return STATUS_INVALID_PARAMETER;
        if (f->vf != NULL) vfs_seek(f->vf, (int64_t)pos, 0);
        break;
    }
    case 19: /* FileAllocationInformation */
    case 20: { /* FileEndOfFileInformation */
        uint64_t size;
        if (a[3] < 8 || !get_user64(a[2], &size)) return STATUS_INVALID_PARAMETER;
        if (f->vf == NULL) return STATUS_ACCESS_DENIED;
        /* FileAllocationInformation solo reserva espacio: no cambia nada aquí. */
        if (cls == 20 && size != vfs_size(f->vf)) {
            int err = vfs_truncate(f->vf, size);
            if (err == FAT_ERR_TOO_BIG) st = STATUS_DISK_FULL;
            else if (err != 0) st = vfs_status(err);
        }
        break;
    }
    default:
        kprintf("MONE: NtSetInformationFile clase %u no soportada\n", cls);
        return STATUS_INVALID_INFO_CLASS;
    }
    nt_set_iosb(a[1], st, 0);
    return st;
}

/* Lee los datos de un archivo abierto para una sección. */
ntstatus nt_file_section_data(struct process *p, uint64_t file_handle, struct nt_section *s) {
    struct nt_file *f = (struct nt_file *)nt_handle_get(p, file_handle, NT_FILE);
    if (f == NULL) return STATUS_INVALID_HANDLE;
    if (f->kind != NT_FILE_DISK) return 0xc0000020u; /* STATUS_INVALID_FILE_FOR_SECTION */
    const char *sys = "/sistema";
    size_t sl = str_len(sys);
    bool system = name_equal(sys, f->path, sl) && f->path[sl] == '/';
    if (system) {
        if (!nt_cache_file(f->path, &s->data, &s->size)) return STATUS_OBJECT_NAME_NOT_FOUND;
    } else {
        void *data;
        size_t size;
        if (!vfs_read_all(f->path, &data, &size)) return STATUS_OBJECT_NAME_NOT_FOUND;
        s->data = data;
        s->size = size;
        s->owns_data = true;
    }
    uint16_t name[NT_NAME_MAX];
    size_t n = file_name(f, name, NT_NAME_MAX - 24);
    const char *dev = "\\Device\\HarddiskVolume1";
    size_t d = 0;
    for (; dev[d] != '\0'; d++) s->nt_name[d] = (uint16_t)dev[d];
    memcpy(s->nt_name + d, name, (n + 1) * 2);
    return STATUS_SUCCESS;
}

/* --- Atributos por nombre --- */

static ntstatus stat_by_attr(uint64_t attr, struct file_facts *x) {
    char *name = kmalloc(NAME_MAX_BYTES);
    char path[256];
    if (name == NULL) return STATUS_NO_MEMORY;
    ntstatus st = nt_get_object_name(attr, name, NAME_MAX_BYTES);
    enum nt_path_kind kind = st == STATUS_SUCCESS ? nt_path_to_mone(name, path, sizeof(path)) : NT_PATH_INVALID;
    kfree(name);
    if (st != STATUS_SUCCESS) return st;
    memset(x, 0, sizeof(*x));
    if (kind == NT_PATH_CONSOLE || kind == NT_PATH_NULL) {
        x->attrs = FILE_ATTRIBUTE_NORMAL;
        return STATUS_SUCCESS;
    }
    if (kind != NT_PATH_FILE) return STATUS_OBJECT_PATH_NOT_FOUND;
    struct vfs_entry e;
    if (!vfs_stat(path, &e)) return STATUS_OBJECT_NAME_NOT_FOUND;
    x->is_dir = e.is_dir;
    x->size = e.is_dir ? 0 : e.size;
    x->attrs = e.is_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
    return STATUS_SUCCESS;
}

/* NtQueryAttributesFile(attr, *FILE_BASIC_INFORMATION) */
ntstatus nt_NtQueryAttributesFile(struct interrupt_frame *fr, const uint64_t *a) {
    (void)fr;
    struct file_facts x;
    ntstatus st = stat_by_attr(a[0], &x);
    if (st != STATUS_SUCCESS) return st;
    uint8_t b[0x28];
    basic_info(b, &x);
    return copy_to_user(a[1], b, sizeof(b)) ? STATUS_SUCCESS : STATUS_ACCESS_VIOLATION;
}

/* NtQueryFullAttributesFile(attr, *FILE_NETWORK_OPEN_INFORMATION) */
ntstatus nt_NtQueryFullAttributesFile(struct interrupt_frame *fr, const uint64_t *a) {
    (void)fr;
    struct file_facts x;
    ntstatus st = stat_by_attr(a[0], &x);
    if (st != STATUS_SUCCESS) return st;
    uint8_t b[0x38];
    network_info(b, &x);
    return copy_to_user(a[1], b, sizeof(b)) ? STATUS_SUCCESS : STATUS_ACCESS_VIOLATION;
}

/* NtDeleteFile(attr) */
ntstatus nt_NtDeleteFile(struct interrupt_frame *fr, const uint64_t *a) {
    (void)fr;
    char *name = kmalloc(NAME_MAX_BYTES);
    char path[256];
    if (name == NULL) return STATUS_NO_MEMORY;
    ntstatus st = nt_get_object_name(a[0], name, NAME_MAX_BYTES);
    if (st == STATUS_SUCCESS && nt_path_to_mone(name, path, sizeof(path)) != NT_PATH_FILE) {
        st = STATUS_OBJECT_PATH_NOT_FOUND;
    }
    kfree(name);
    if (st != STATUS_SUCCESS) return st;
    int err = vfs_remove(path);
    return err < 0 ? vfs_status(err) : STATUS_SUCCESS;
}

/* NtQueryVolumeInformationFile(handle, iosb, buffer, length, class) */
ntstatus nt_NtQueryVolumeInformationFile(struct interrupt_frame *fr, const uint64_t *a) {
    (void)fr;
    struct nt_file *f = get_file(a[0]);
    if (f == NULL) return STATUS_INVALID_HANDLE;
    struct file_facts x;
    facts_of(f, &x);
    uint8_t b[0x40];
    memset(b, 0, sizeof(b));
    size_t n;
    uint32_t cls = (uint32_t)a[4];
    switch (cls) {
    case 1: { /* FileFsVolumeInformation: fecha, número de serie, etiqueta "MONE" */
        put64(b, nt_system_time());
        put32(b + 8, 0x4d4f4e45);
        put32(b + 12, 8);
        b[16] = 0;
        const char *label = "MONE";
        for (int i = 0; i < 4; i++) {
            b[18 + i * 2] = (uint8_t)label[i];
        }
        n = 26;
        break;
    }
    case 3: case 7: { /* FileFsSizeInformation / FileFsFullSizeInformation */
        uint64_t total = 0;
        int64_t free_bytes = 0;
        vfs_space(f->path[0] != '\0' ? f->path : "/", &total, &free_bytes);
        if (free_bytes < 0) free_bytes = 0;
        put64(b, total / 4096);
        put64(b + 8, (uint64_t)free_bytes / 4096);
        if (cls == 7) {
            put64(b + 16, (uint64_t)free_bytes / 4096);
            put32(b + 24, 8);
            put32(b + 28, 512);
            n = 32;
        } else {
            put32(b + 16, 8);
            put32(b + 20, 512);
            n = 24;
        }
        break;
    }
    case 4: /* FileFsDeviceInformation */
        put32(b, x.device);
        put32(b + 4, 0);
        n = 8;
        break;
    case 5: { /* FileFsAttributeInformation */
        put32(b, 0x3);       /* Distingue y conserva mayúsculas. */
        put32(b + 4, 255);
        const char *fs = "FAT32";
        put32(b + 8, 10);
        for (int i = 0; i < 5; i++) b[12 + i * 2] = (uint8_t)fs[i];
        n = 22;
        break;
    }
    default:
        kprintf("MONE: NtQueryVolumeInformationFile clase %u no soportada\n", cls);
        return STATUS_INVALID_INFO_CLASS;
    }
    if (a[3] < n) return STATUS_BUFFER_OVERFLOW;
    if (!copy_to_user(a[2], b, n)) return STATUS_ACCESS_VIOLATION;
    nt_set_iosb(a[1], STATUS_SUCCESS, n);
    return STATUS_SUCCESS;
}

/* --- Listar carpetas --- */

struct dir_walk {
    uint32_t want;      /* Índice de la entrada buscada. */
    uint32_t index;
    bool found;
    struct vfs_entry entry;
};

static bool dir_visit(const struct vfs_entry *e, void *ctx) {
    struct dir_walk *w = ctx;
    if (w->index++ == w->want) {
        w->entry = *e;
        w->found = true;
        return false;
    }
    return true;
}

/* ¿Encaja name con el patrón de Windows (* y ?), sin distinguir mayúsculas? */
/* Comodines de nombres de archivo, como en Windows. Además de * y ?, kernelbase
 * manda los "comodines DOS": < (como * pero sin pasar del último punto),
 * > (un carácter, o ninguno ante un punto o al final) y " (un punto, o
 * nada al final). FindFirstFile("7za.*") pide 7za"*.
 * Se recorre el patrón una vez llevando el conjunto de posiciones del nombre
 * a las que se puede llegar: tiempo proporcional a patrón × nombre, sin
 * recursión. (Probar cada reparto de los * podía tardar años con un patrón
 * como "*****...a", y un programa lo usaría para colgar el sistema.) */
#define MATCH_MAX_NAME 512

static bool match(const uint16_t *pat, size_t plen, const uint16_t *name, size_t nlen) {
    if (nlen > MATCH_MAX_NAME) return false;
    bool cur[MATCH_MAX_NAME + 1], next[MATCH_MAX_NAME + 1];
    size_t last_dot = nlen; /* nlen: sin punto. */
    for (size_t i = 0; i < nlen; i++) if (name[i] == '.') last_dot = i;
    for (size_t j = 0; j <= nlen; j++) cur[j] = j == 0;
    for (size_t k = 0; k < plen; k++) {
        uint16_t c = pat[k];
        bool any = false;
        for (size_t j = 0; j <= nlen; j++) next[j] = false;
        if (c == '*') {
            bool on = false;
            for (size_t j = 0; j <= nlen; j++) { on = on || cur[j]; next[j] = on; }
        } else if (c == '<') {
            /* Desde j se puede llegar hasta el último punto (sin pasarlo) o al final. */
            size_t reach = 0;
            bool on = false;
            for (size_t j = 0; j <= nlen; j++) {
                if (cur[j]) {
                    size_t limit = last_dot != nlen && last_dot >= j ? last_dot : nlen;
                    if (!on || limit > reach) reach = limit;
                    on = true;
                }
                if (on && j <= reach) next[j] = true;
            }
        } else {
            for (size_t j = 0; j <= nlen; j++) {
                if (!cur[j]) continue;
                if (c == '>') {
                    if (j == nlen || name[j] == '.') next[j] = true; else next[j + 1] = true;
                } else if (c == '"') {
                    if (j == nlen) next[j] = true;
                    else if (name[j] == '.') next[j + 1] = true;
                } else if (j < nlen && (c == '?' || unicode_fold(c) == unicode_fold(name[j]))) {
                    next[j + 1] = true;
                }
            }
        }
        for (size_t j = 0; j <= nlen; j++) { cur[j] = next[j]; any = any || cur[j]; }
        if (!any) return false;
    }
    return cur[nlen];
}

static size_t to_utf16(const char *s, uint16_t *out, size_t count) {
    size_t n = 0;
    while (*s != '\0' && n + 1 < count) {
        uint32_t cp = utf8_next(&s);
        out[n++] = cp > 0xffff ? 0xfffd : (uint16_t)cp;
    }
    out[n] = 0;
    return n;
}

/* NtQueryDirectoryFile(handle, event, apc, ctx, iosb, buffer, length, class, single, mask, restart) */
ntstatus nt_NtQueryDirectoryFile(struct interrupt_frame *fr, const uint64_t *a) {
    (void)fr;
    struct nt_file *f = get_file(a[0]);
    if (f == NULL) return STATUS_INVALID_HANDLE;
    if (f->kind != NT_FILE_DIR) return STATUS_INVALID_PARAMETER;
    uint32_t cls = (uint32_t)a[7];
    /* Tamaño fijo de cada clase antes del nombre, y dónde va la longitud del nombre. */
    size_t fixed, name_len_off;
    switch (cls) {
    case 1:  fixed = 0x40; name_len_off = 0x3c; break;  /* FileDirectoryInformation */
    case 2:  fixed = 0x44; name_len_off = 0x3c; break;  /* FileFullDirectoryInformation */
    case 3:  fixed = 0x5e; name_len_off = 0x3c; break;  /* FileBothDirectoryInformation */
    case 12: fixed = 0x0c; name_len_off = 0x08; break;  /* FileNamesInformation */
    case 37: fixed = 0x68; name_len_off = 0x3c; break;  /* FileIdBothDirectoryInformation */
    case 38: fixed = 0x50; name_len_off = 0x3c; break;  /* FileIdFullDirectoryInformation */
    case 60: fixed = 0x58; name_len_off = 0x3c; break;  /* FileIdExtdDirectoryInformation */
    case 63: fixed = 0x72; name_len_off = 0x3c; break;  /* FileIdExtdBothDirectoryInformation */
    default:
        kprintf("MONE: NtQueryDirectoryFile clase %u no soportada\n", cls);
        return STATUS_INVALID_INFO_CLASS;
    }
    uint16_t pat[260];
    size_t plen = 1;
    pat[0] = '*';
    if (a[9] != 0) {
        char m[260];
        size_t ml;
        if (!nt_get_ustring(a[9], m, sizeof(m), &ml)) return STATUS_ACCESS_VIOLATION;
        plen = to_utf16(m, pat, 260);
    }
    if ((uint8_t)a[10]) f->dir_next = 0;
    uint8_t *out = kzalloc((uint32_t)a[6] < 65536 ? (uint32_t)a[6] : 65536);
    if (out == NULL) return STATUS_NO_MEMORY;
    size_t cap = (uint32_t)a[6] < 65536 ? (uint32_t)a[6] : 65536, pos = 0, last = 0;
    bool any = false;
    ntstatus st = STATUS_SUCCESS;
    for (;;) {
        struct dir_walk w = { .want = f->dir_next };
        uint16_t name[260];
        size_t nlen;
        bool dot = false;
        /* Primero "." y "..", como en Windows. */
        if (f->dir_next < 2) {
            name[0] = name[1] = '.';
            nlen = f->dir_next + 1;
            name[nlen] = 0;
            dot = true;
            memset(&w.entry, 0, sizeof(w.entry));
            w.entry.is_dir = true;
        } else {
            w.want = f->dir_next - 2;
            vfs_list(f->path, dir_visit, &w);
            if (!w.found) break;
            nlen = to_utf16(w.entry.name, name, 260);
        }
        if (!match(pat, plen, name, nlen) && !(dot && plen == 1 && pat[0] == '*')) {
            f->dir_next++;
            continue;
        }
        size_t need = (fixed + nlen * 2 + 7) & ~7ull;
        if (pos + fixed + nlen * 2 > cap) {
            if (!any) st = STATUS_BUFFER_OVERFLOW;
            break;
        }
        uint8_t *e = out + pos;
        if (cls != 12) {
            uint64_t t = nt_system_time();
            put32(e + 4, f->dir_next);
            put64(e + 0x08, t);
            put64(e + 0x10, t);
            put64(e + 0x18, t);
            put64(e + 0x20, t);
            put64(e + 0x28, w.entry.is_dir ? 0 : w.entry.size);
            put64(e + 0x30, w.entry.is_dir ? 0 : (w.entry.size + 4095) & ~4095ull);
            put32(e + 0x38, w.entry.is_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE);
        }
        put32(e + name_len_off, (uint32_t)(nlen * 2));
        memcpy(e + fixed, name, nlen * 2);
        if (any) put32(out + last, (uint32_t)(pos - last));
        last = pos;
        pos += need;
        any = true;
        f->dir_next++;
        if ((uint8_t)a[8]) break;
    }
    if (any) {
        if (!copy_to_user(a[5], out, pos < cap ? pos : cap)) st = STATUS_ACCESS_VIOLATION;
    } else if (st == STATUS_SUCCESS) {
        st = STATUS_NO_MORE_FILES;
    }
    kfree(out);
    nt_set_iosb(a[4], st, any ? pos : 0);
    signal_event(a[1]);
    return st;
}
