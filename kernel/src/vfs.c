/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "block.h"
#include "console.h"
#include "fat.h"
#include "heap.h"
#include "ntfs.h"
#include "sched.h"
#include "utf8.h"
#include "vfs.h"
#include "users.h"
#include "process.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

#define MAX_FILE_SIZE (64u * 1024 * 1024)
#define MAX_MOUNTS    16

enum fs_type { FS_FAT, FS_NTFS };

struct mount {
    enum fs_type type;
    union {
        struct fat_volume *fat;
        struct ntfs_volume *ntfs;
    } vol;
    struct block_device *dev;
    char path[48];
    char description[80];
};

/* Un archivo o carpeta de cualquier volumen. */
struct node {
    int mount;
    union {
        struct fat_entry fat;
        struct ntfs_entry ntfs;
    } u;
};

struct vfs_file {
    struct node node;
    uint64_t pos;
    int flags;
};

static struct mount mounts[MAX_MOUNTS]; /* mounts[0] es "/". */
static int mount_count;
static volatile bool busy;

/* Un solo hilo a la vez dentro del sistema de archivos. */
static void lock(void) {
    for (;;) {
        uint64_t flags = console_lock();
        if (!busy) {
            busy = true;
            console_unlock(flags);
            return;
        }
        console_unlock(flags);
        thread_yield();
    }
}

static void unlock(void) {
    busy = false;
}

static void append(char *out, size_t size, size_t *pos, const char *text) {
    for (; *text != '\0' && *pos + 1 < size; text++) {
        out[(*pos)++] = *text;
    }
    out[*pos] = '\0';
}

static void add_mount(enum fs_type type, void *vol, struct block_device *dev) {
    struct mount *m = &mounts[mount_count];
    m->type = type;
    if (type == FS_FAT) {
        m->vol.fat = vol;
    } else {
        m->vol.ntfs = vol;
    }
    m->dev = dev;
    size_t pos = 0;
    if (mount_count == 0) {
        append(m->path, sizeof(m->path), &pos, "/");
    } else {
        append(m->path, sizeof(m->path), &pos, "/" VFS_MOUNTS_DIR "/");
        append(m->path, sizeof(m->path), &pos, dev->name);
    }
    pos = 0;
    append(m->description, sizeof(m->description), &pos, type == FS_FAT ? fat_type_name(vol) : "NTFS");
    append(m->description, sizeof(m->description), &pos, " '");
    append(m->description, sizeof(m->description), &pos, type == FS_FAT ? fat_label(vol) : ntfs_label(vol));
    append(m->description, sizeof(m->description), &pos, "' en ");
    append(m->description, sizeof(m->description), &pos, dev->name);
    mount_count++;
}

int vfs_init(void) {
    struct block_device *devs[BLOCK_MAX_DEVICES];
    void *vols[BLOCK_MAX_DEVICES];
    enum fs_type types[BLOCK_MAX_DEVICES];
    int found = 0;
    /* Primero las particiones, luego los discos enteros (sin tabla de particiones). */
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < block_count() && found < MAX_MOUNTS; i++) {
            struct block_device *dev = block_get(i);
            if ((pass == 0) != (dev->parent != NULL)) {
                continue;
            }
            /* Un disco entero con particiones ya montadas no se vuelve a mirar. */
            bool has_children = false;
            for (int j = 0; j < block_count(); j++) {
                if (block_get(j)->parent == dev) has_children = true;
            }
            if (has_children) {
                continue;
            }
            void *vol = fat_mount(dev);
            enum fs_type type = FS_FAT;
            if (vol == NULL) {
                vol = ntfs_mount(dev);
                type = FS_NTFS;
            }
            if (vol != NULL) {
                devs[found] = dev;
                vols[found] = vol;
                types[found] = type;
                found++;
            }
        }
    }
    /* En "/" va el primer FAT (se puede escribir); si no hay, el primero que haya. */
    int root = -1;
    for (int i = 0; i < found && root < 0; i++) {
        if (types[i] == FS_FAT) root = i;
    }
    if (root < 0 && found > 0) root = 0;
    if (root >= 0) {
        add_mount(types[root], vols[root], devs[root]);
    }
    for (int i = 0; i < found; i++) {
        if (i != root) add_mount(types[i], vols[i], devs[i]);
    }
    return mount_count;
}

int vfs_mount_count(void) {
    return mount_count;
}

struct block_device *vfs_mount_device(int index) {
    return index >= 0 && index < mount_count ? mounts[index].dev : NULL;
}

const char *vfs_mount_path(int index) {
    return index >= 0 && index < mount_count ? mounts[index].path : "";
}

const char *vfs_mount_description(int index) {
    return index >= 0 && index < mount_count ? mounts[index].description : "";
}

const char *vfs_mount_point(struct block_device *dev) {
    for (int i = 0; i < mount_count; i++) {
        if (mounts[i].dev == dev) return mounts[i].path;
    }
    return NULL;
}

/* --- Rutas --- */

enum target { T_NODE_PATH, T_MOUNTS_DIR };

/* Decide qué volumen corresponde a una ruta. *rest queda con la ruta dentro
 * de ese volumen. T_MOUNTS_DIR es la carpeta virtual "/discos". */
static int resolve(const char *path, int *mount, const char **rest, enum target *target) {
    if (mount_count == 0) {
        return FAT_ERR_NOT_FOUND;
    }
    const char *p = path;
    while (*p == '/') p++;
    const char *end = p;
    while (*end != '\0' && *end != '/') end++;
    if (mount_count > 1 && name_equal(VFS_MOUNTS_DIR, p, (size_t)(end - p))) {
        const char *name = end;
        while (*name == '/') name++;
        if (*name == '\0') {
            *target = T_MOUNTS_DIR;
            return FAT_OK;
        }
        const char *name_end = name;
        while (*name_end != '\0' && *name_end != '/') name_end++;
        for (int i = 1; i < mount_count; i++) {
            if (name_equal(mounts[i].dev->name, name, (size_t)(name_end - name))) {
                *mount = i;
                *rest = name_end;
                *target = T_NODE_PATH;
                return FAT_OK;
            }
        }
        return FAT_ERR_NOT_FOUND;
    }
    *mount = 0;
    *rest = path;
    *target = T_NODE_PATH;
    return FAT_OK;
}

static bool node_lookup(int mount, const char *path, struct node *out) {
    out->mount = mount;
    if (mounts[mount].type == FS_FAT) {
        return fat_lookup(mounts[mount].vol.fat, path, &out->u.fat);
    }
    return ntfs_lookup(mounts[mount].vol.ntfs, path, &out->u.ntfs);
}

static void copy_name(char *dst, const char *src) {
    size_t i = 0;
    for (; src[i] != '\0' && i + 1 < VFS_NAME_MAX; i++) dst[i] = src[i];
    dst[i] = '\0';
}

static void node_entry(const struct node *n, struct vfs_entry *out) {
    if (mounts[n->mount].type == FS_FAT) {
        copy_name(out->name, n->u.fat.name);
        out->is_dir = n->u.fat.is_dir;
        out->size = n->u.fat.size;
    } else {
        copy_name(out->name, n->u.ntfs.name);
        out->is_dir = n->u.ntfs.is_dir;
        out->size = n->u.ntfs.size;
    }
}

static bool node_is_dir(const struct node *n) {
    return mounts[n->mount].type == FS_FAT ? n->u.fat.is_dir : n->u.ntfs.is_dir;
}

static uint64_t node_size(const struct node *n) {
    return mounts[n->mount].type == FS_FAT ? n->u.fat.size : n->u.ntfs.size;
}

static int64_t node_read(struct node *n, uint64_t offset, void *buf, uint64_t len) {
    if (mounts[n->mount].type == FS_FAT) {
        return fat_read(mounts[n->mount].vol.fat, &n->u.fat, offset, buf, len);
    }
    return ntfs_read(mounts[n->mount].vol.ntfs, &n->u.ntfs, offset, buf, len);
}

struct list_ctx {
    bool (*visit)(const struct vfs_entry *, void *);
    void *ctx;
    struct vfs_entry entry;
    bool saw_mounts_dir;
};

static bool fat_visit(const struct fat_entry *e, void *ctx) {
    struct list_ctx *l = ctx;
    copy_name(l->entry.name, e->name);
    l->entry.is_dir = e->is_dir;
    l->entry.size = e->size;
    if (name_equal(VFS_MOUNTS_DIR, e->name, 6) && e->name[6] == '\0') l->saw_mounts_dir = true;
    return l->visit(&l->entry, l->ctx);
}

static bool ntfs_visit(const struct ntfs_entry *e, void *ctx) {
    struct list_ctx *l = ctx;
    copy_name(l->entry.name, e->name);
    l->entry.is_dir = e->is_dir;
    l->entry.size = e->size;
    return l->visit(&l->entry, l->ctx);
}

bool vfs_stat(const char *path, struct vfs_entry *out) {
    int mount;
    const char *rest;
    enum target target;
    if (vfs_access(path, false) != FAT_OK) return false;
    if (resolve(path, &mount, &rest, &target) != FAT_OK) return false;
    if (target == T_MOUNTS_DIR) {
        memset(out, 0, sizeof(*out));
        copy_name(out->name, VFS_MOUNTS_DIR);
        out->is_dir = true;
        return true;
    }
    struct node *n = kmalloc(sizeof(*n));
    if (n == NULL) return false;
    lock();
    bool ok = node_lookup(mount, rest, n);
    unlock();
    if (ok) node_entry(n, out);
    kfree(n);
    return ok;
}

bool vfs_list(const char *path, bool (*visit)(const struct vfs_entry *, void *), void *ctx) {
    if (vfs_access(path, false) != FAT_OK) return false;
    int mount;
    const char *rest;
    enum target target;
    if (resolve(path, &mount, &rest, &target) != FAT_OK) return false;
    struct list_ctx *l = kzalloc(sizeof(*l));
    if (l == NULL) return false;
    l->visit = visit;
    l->ctx = ctx;
    bool ok = true;
    if (target == T_MOUNTS_DIR) {
        for (int i = 1; i < mount_count && ok; i++) {
            copy_name(l->entry.name, mounts[i].dev->name);
            l->entry.is_dir = true;
            l->entry.size = 0;
            ok = visit(&l->entry, ctx);
        }
        kfree(l);
        return true;
    }
    struct node *n = kmalloc(sizeof(*n));
    lock();
    ok = n != NULL && node_lookup(mount, rest, n) && node_is_dir(n);
    bool is_root = false;
    if (ok && mounts[mount].type == FS_FAT) {
        is_root = !n->u.fat.has_dirent;
        ok = fat_list(mounts[mount].vol.fat, &n->u.fat, fat_visit, l);
    } else if (ok) {
        ok = ntfs_list(mounts[mount].vol.ntfs, &n->u.ntfs, ntfs_visit, l);
        is_root = n->u.ntfs.name[0] == '/';
    }
    unlock();
    /* En "/" se ve también la carpeta virtual con los demás volúmenes. */
    if (ok && mount == 0 && is_root && mount_count > 1 && !l->saw_mounts_dir) {
        copy_name(l->entry.name, VFS_MOUNTS_DIR);
        l->entry.is_dir = true;
        l->entry.size = 0;
        visit(&l->entry, ctx);
    }
    kfree(n);
    kfree(l);
    return ok;
}

bool vfs_read_all(const char *path, void **data, size_t *size) {
    int err;
    struct vfs_file *f = vfs_open(path, VFS_READ, &err);
    if (f == NULL) return false;
    uint64_t total = vfs_size(f);
    void *buf = NULL;
    bool ok = total <= MAX_FILE_SIZE && (buf = kmalloc(total > 0 ? total : 1)) != NULL
              && vfs_read(f, buf, total) == (int64_t)total;
    vfs_close(f);
    if (!ok) {
        kfree(buf);
        return false;
    }
    *data = buf;
    *size = total;
    return true;
}

const char *vfs_error_text(int err) {
    return mount_count == 0 ? "no hay ningun disco con archivos" : fat_error_text(err);
}

bool vfs_space(const char *path, uint64_t *total, int64_t *free) {
    int mount;
    const char *rest;
    enum target target;
    if (resolve(path, &mount, &rest, &target) != FAT_OK || target != T_NODE_PATH) return false;
    struct mount *m = &mounts[mount];
    if (m->type == FS_FAT) {
        *total = fat_total_bytes(m->vol.fat);
        lock();
        *free = (int64_t)fat_free_bytes(m->vol.fat);
        unlock();
    } else {
        *total = ntfs_total_bytes(m->vol.ntfs);
        *free = -1;
    }
    return true;
}

/* Escribe en out la ruta como la entiende el disco: trozos separados por
 * "/", "." y ".." ya resueltos, en minúsculas y sin puntos ni espacios al
 * final de cada trozo ("SISTEMA." es "sistema"). Así "/programas/../Sistema"
 * no esquiva las reglas. Devuelve cuántos trozos tiene, o -1 si no cabe. */
int vfs_normalize(const char *path, char *out, size_t size) {
    size_t len = 0;
    int depth = 0;
    const char *p = path;
    if (size < 2) return -1;
    while (*p != '\0') {
        while (*p == '/' || *p == '\\') p++;
        const char *s = p;
        while (*p != '\0' && *p != '/' && *p != '\\') p++;
        size_t n = (size_t)(p - s);
        if (n == 0 || (n == 1 && s[0] == '.')) continue;
        if (n == 2 && s[0] == '.' && s[1] == '.') {
            if (depth > 0) {
                depth--;
                while (len > 0 && out[len - 1] != '/') len--;
                if (len > 0) len--; /* Quita la "/" del trozo. */
            }
            continue;
        }
        while (n > 0 && (s[n - 1] == '.' || s[n - 1] == ' ')) n--;
        if (len + 1 + n + 1 > size) return -1;
        out[len++] = '/';
        for (size_t i = 0; i < n; i++) {
            char c = s[i];
            out[len++] = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
        }
        depth++;
    }
    if (len == 0) out[len++] = '/';
    out[len] = '\0';
    return depth;
}

/* ¿norm (normalizada) es dir o está dentro de dir? */
static bool inside(const char *norm, const char *dir) {
    size_t i = 0;
    while (dir[i] != '\0' && norm[i] == dir[i]) i++;
    return dir[i] == '\0' && (norm[i] == '\0' || norm[i] == '/');
}

bool vfs_is_system_path(const char *path) {
    char norm[VFS_PATH_MAX];
    return vfs_normalize(path, norm, sizeof(norm)) < 0 || inside(norm, "/sistema");
}

/* Reglas para un programa aislado: solo ve lo indispensable. */
static int isolated_access(const struct process *p, const char *norm, int depth, bool write) {
    char home[VFS_PATH_MAX];
    users_home(p->user.name, home, sizeof(home));
    if (p->user.name[0] != '\0' && inside(norm, home)) return FAT_OK;   /* Su carpeta personal. */
    if (inside(norm, "/temp")) return FAT_OK;                           /* Archivos temporales. */
    if (write) return FAT_ERR_DENIED;
    if (depth == 0 || inside(norm, "/sistema")) return FAT_OK;          /* La raíz y las DLL. */
    if (p->app_dir[0] != '\0' && inside(norm, p->app_dir)) return FAT_OK; /* Su propia carpeta. */
    if (depth == 1 && (inside(norm, "/usuarios") || inside(norm, "/temp"))) return FAT_OK;
    return FAT_ERR_DENIED;
}

/* Quién puede tocar qué (etapa 7b):
 *  - /sistema: todos leen, nadie cambia nada.
 *  - /configuracion (la lista de usuarios): solo el kernel.
 *  - /usuarios/<nombre>: solo ese usuario y los administradores.
 *  - /usuarios y /programas: todos leen, solo los administradores cambian.
 *  - El resto del disco: todos.
 *  - Un programa aislado, además, solo lee /sistema y su propia carpeta, y
 *    solo escribe en la carpeta de su usuario y en /temp. */
int vfs_access(const char *path, bool write) {
    if (users_system_active()) return FAT_OK;
    char norm[VFS_PATH_MAX];
    int depth = vfs_normalize(path, norm, sizeof(norm));
    if (depth < 0) return FAT_ERR_BAD_NAME;
    if (inside(norm, "/sistema") && write) return FAT_ERR_PROTECTED;
    if (inside(norm, "/configuracion")) return FAT_ERR_DENIED;
    struct process *p = process_current();
    if (p != NULL && p->isolated) {
        int err = isolated_access(p, norm, depth, write);
        if (err != FAT_OK) return err;
    }
    const struct identity *who = users_current();
    if (inside(norm, "/usuarios")) {
        if (who->admin) return FAT_OK;
        char home[VFS_PATH_MAX];
        users_home(who->name, home, sizeof(home));
        if (who->name[0] != '\0' && inside(norm, home) && (depth >= 3 || !write)) {
            return FAT_OK; /* Su carpeta (pero no borrarla ni renombrarla). */
        }
        return depth == 1 && !write ? FAT_OK : FAT_ERR_DENIED;
    }
    if (inside(norm, "/programas") && write && !who->admin) return FAT_ERR_DENIED;
    return FAT_OK;
}

/* Volumen FAT para una operación de escritura sobre path. */
static int writable(const char *path, struct fat_volume **vol, const char **rest) {
    int mount;
    enum target target;
    int err = vfs_access(path, true);
    if (err != FAT_OK) return err;
    err = resolve(path, &mount, rest, &target);
    if (err != FAT_OK) return err;
    if (target != T_NODE_PATH) return FAT_ERR_READ_ONLY;
    if (mounts[mount].type != FS_FAT) return FAT_ERR_READ_ONLY;
    *vol = mounts[mount].vol.fat;
    return FAT_OK;
}

int vfs_write_all(const char *path, const void *data, size_t size, bool append_mode) {
    int err;
    struct vfs_file *f = vfs_open(path, VFS_WRITE | VFS_CREATE | (append_mode ? VFS_APPEND : VFS_TRUNCATE), &err);
    if (f == NULL) return err;
    int64_t n = vfs_write(f, data, size);
    vfs_close(f);
    return n < 0 ? (int)n : FAT_OK;
}

int vfs_mkdir(const char *path) {
    struct fat_volume *vol;
    const char *rest;
    int err = writable(path, &vol, &rest);
    if (err != FAT_OK) return err;
    lock();
    err = fat_create(vol, rest, true, NULL);
    unlock();
    return err;
}

int vfs_remove(const char *path) {
    struct fat_volume *vol;
    const char *rest;
    int err = writable(path, &vol, &rest);
    if (err != FAT_OK) return err;
    lock();
    err = fat_remove(vol, rest);
    unlock();
    return err;
}

int vfs_rename(const char *from, const char *to) {
    struct fat_volume *vol, *vol2;
    const char *rest, *rest2;
    int err = writable(from, &vol, &rest);
    if (err == FAT_OK) err = writable(to, &vol2, &rest2);
    if (err != FAT_OK) return err;
    if (vol != vol2) return FAT_ERR_INVALID; /* Entre discos hay que copiar. */
    lock();
    err = fat_rename(vol, rest, rest2);
    unlock();
    return err;
}

struct vfs_file *vfs_open(const char *path, int flags, int *err_out) {
    int mount, err;
    const char *rest;
    enum target target;
    struct vfs_file *f = NULL;
    err = resolve(path, &mount, &rest, &target);
    if (err == FAT_OK && target != T_NODE_PATH) err = FAT_ERR_IS_DIR;
    if (err == FAT_OK && (flags & (VFS_WRITE | VFS_CREATE | VFS_TRUNCATE)) && mounts[mount].type != FS_FAT) {
        err = FAT_ERR_READ_ONLY;
    }
    if (err == FAT_OK) {
        err = vfs_access(path, (flags & (VFS_WRITE | VFS_CREATE | VFS_TRUNCATE | VFS_APPEND)) != 0);
    }
    if (err == FAT_OK && (f = kzalloc(sizeof(*f))) == NULL) err = FAT_ERR_FULL;
    if (err == FAT_OK) {
        f->flags = flags;
        f->node.mount = mount;
        lock();
        if (!node_lookup(mount, rest, &f->node)) {
            err = (flags & VFS_CREATE) ? fat_create(mounts[mount].vol.fat, rest, false, &f->node.u.fat)
                                       : FAT_ERR_NOT_FOUND;
        } else if (node_is_dir(&f->node)) {
            err = FAT_ERR_IS_DIR;
        } else if ((flags & VFS_TRUNCATE) && (flags & VFS_WRITE)) {
            err = fat_truncate(mounts[mount].vol.fat, &f->node.u.fat, 0);
        }
        unlock();
        if (err != FAT_OK) {
            kfree(f);
            f = NULL;
        }
    }
    if (err_out != NULL) *err_out = err;
    return f;
}

int64_t vfs_read(struct vfs_file *f, void *buf, uint64_t len) {
    if (!(f->flags & VFS_READ)) return FAT_ERR_INVALID;
    lock();
    int64_t n = node_read(&f->node, f->pos, buf, len);
    unlock();
    if (n < 0) return FAT_ERR_IO;
    f->pos += (uint64_t)n;
    return n;
}

int64_t vfs_write(struct vfs_file *f, const void *buf, uint64_t len) {
    if (!(f->flags & VFS_WRITE)) return FAT_ERR_INVALID;
    if (mounts[f->node.mount].type != FS_FAT) return FAT_ERR_READ_ONLY;
    lock();
    if (f->flags & VFS_APPEND) {
        f->pos = f->node.u.fat.size;
    }
    int64_t n = fat_write(mounts[f->node.mount].vol.fat, &f->node.u.fat, f->pos, buf, len);
    unlock();
    if (n > 0) f->pos += (uint64_t)n;
    return n;
}

int64_t vfs_seek(struct vfs_file *f, int64_t offset, int whence) {
    if (whence < 0 || whence > 2) return FAT_ERR_INVALID;
    int64_t base = whence == 0 ? 0 : whence == 1 ? (int64_t)f->pos : (int64_t)node_size(&f->node);
    int64_t pos = base + offset;
    if (pos < 0) return FAT_ERR_INVALID;
    f->pos = (uint64_t)pos;
    return pos;
}

int vfs_truncate(struct vfs_file *f, uint64_t size) {
    if (!(f->flags & VFS_WRITE)) return FAT_ERR_INVALID;
    if (mounts[f->node.mount].type != FS_FAT) return FAT_ERR_READ_ONLY;
    if (size > 0xffffffffull) return FAT_ERR_TOO_BIG;
    lock();
    int err = fat_truncate(mounts[f->node.mount].vol.fat, &f->node.u.fat, (uint32_t)size);
    unlock();
    return err;
}

uint64_t vfs_size(struct vfs_file *f) {
    return node_size(&f->node);
}

void vfs_close(struct vfs_file *f) {
    kfree(f);
}
