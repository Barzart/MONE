/* SPDX-License-Identifier: GPL-2.0-or-later */
/* NTFS, solo lectura.
 *
 * Todo en NTFS es un archivo descrito por un registro de 1 KiB (normalmente)
 * en la tabla maestra $MFT. Cada registro tiene atributos: $FILE_NAME,
 * $DATA (el contenido), $INDEX_ROOT y $INDEX_ALLOCATION (el índice de una
 * carpeta, un árbol B ordenado por nombre)... Un atributo pequeño va dentro
 * del registro ("residente"); uno grande se guarda en clústeres descritos por
 * una lista de tramos ("runlist"). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "block.h"
#include "console.h"
#include "heap.h"
#include "ntfs.h"
#include "utf8.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);

#define ATTR_ATTRIBUTE_LIST   0x20
#define ATTR_FILE_NAME        0x30
#define ATTR_VOLUME_NAME      0x60
#define ATTR_DATA             0x80
#define ATTR_INDEX_ROOT       0x90
#define ATTR_INDEX_ALLOCATION 0xa0
#define ATTR_END              0xffffffffu

#define ATTR_FLAG_COMPRESSED  0x0001
#define ATTR_FLAG_ENCRYPTED   0x4000

#define MFT_RECORD_VOLUME     3
#define MFT_RECORD_ROOT       5
#define MFT_FIRST_USER        24   /* Los anteriores son archivos internos ($MFT, $Bitmap...). */

#define SPARSE                UINT64_MAX
#define MAX_TREE_DEPTH        16

struct run {
    uint64_t vcn;    /* Primer clúster virtual del tramo. */
    uint64_t lcn;    /* Primer clúster en el disco, o SPARSE (todo ceros). */
    uint64_t length;
};

struct runlist {
    struct run *runs;
    uint32_t count, capacity;
};

struct ntfs_volume {
    struct block_device *dev;
    uint32_t sector_size;
    uint32_t cluster_size;
    uint32_t sectors_per_cluster;   /* En sectores del dispositivo. */
    uint32_t record_size;
    uint64_t total_sectors;
    struct runlist mft_runs;
    uint64_t mft_size;
    char label[64];
    uint8_t *cluster_buf;
};

/* Un atributo ya localizado (y, si es grande, con todos sus tramos). */
struct attr_info {
    bool resident;
    uint8_t *value;          /* Copia del valor si es residente (kfree). */
    uint32_t value_len;
    struct runlist rl;
    uint64_t data_size, init_size;
    uint16_t flags;
};

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t le64(const uint8_t *p) { return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32); }

static void runlist_free(struct runlist *rl) {
    kfree(rl->runs);
    rl->runs = NULL;
    rl->count = rl->capacity = 0;
}

static bool runlist_add(struct runlist *rl, uint64_t vcn, uint64_t lcn, uint64_t length) {
    if (rl->count == rl->capacity) {
        uint32_t cap = rl->capacity ? rl->capacity * 2 : 8;
        struct run *runs = kmalloc(cap * sizeof(struct run));
        if (runs == NULL) return false;
        if (rl->runs != NULL) {
            memcpy(runs, rl->runs, rl->count * sizeof(struct run));
            kfree(rl->runs);
        }
        rl->runs = runs;
        rl->capacity = cap;
    }
    rl->runs[rl->count++] = (struct run){ vcn, lcn, length };
    return true;
}

/* Decodifica la lista de tramos de un atributo no residente. */
static bool decode_runs(const uint8_t *p, const uint8_t *end, uint64_t vcn, struct runlist *rl) {
    int64_t lcn = 0;
    while (p < end && *p != 0) {
        int len_bytes = *p & 0x0f, off_bytes = *p >> 4;
        p++;
        if (len_bytes == 0 || len_bytes > 8 || off_bytes > 8 || p + len_bytes + off_bytes > end) {
            return false;
        }
        uint64_t length = 0;
        for (int i = 0; i < len_bytes; i++) length |= (uint64_t)p[i] << (8 * i);
        p += len_bytes;
        if (off_bytes == 0) {
            if (!runlist_add(rl, vcn, SPARSE, length)) return false;
        } else {
            int64_t delta = 0;
            for (int i = 0; i < off_bytes; i++) delta |= (int64_t)((uint64_t)p[i] << (8 * i));
            if (p[off_bytes - 1] & 0x80) { /* Número negativo: extender el signo. */
                for (int i = off_bytes; i < 8; i++) delta |= (int64_t)((uint64_t)0xff << (8 * i));
            }
            lcn += delta;
            if (lcn < 0 || !runlist_add(rl, vcn, (uint64_t)lcn, length)) return false;
        }
        p += off_bytes;
        vcn += length;
    }
    return true;
}

static bool read_clusters(struct ntfs_volume *v, uint64_t lcn, uint32_t count, void *buf) {
    uint64_t lba = lcn * v->sectors_per_cluster;
    if (lba + (uint64_t)count * v->sectors_per_cluster > v->dev->sector_count) {
        return false;
    }
    return block_read(v->dev, lba, count * v->sectors_per_cluster, buf);
}

/* Lee len bytes desde offset de un atributo no residente. Lo que queda más
 * allá de init_size (reservado pero nunca escrito) se lee como ceros. */
static bool read_runs(struct ntfs_volume *v, const struct runlist *rl, uint64_t init_size,
                      uint64_t offset, uint64_t len, uint8_t *out) {
    uint64_t cs = v->cluster_size;
    uint32_t r = 0;
    while (len > 0) {
        if (offset >= init_size) {
            memset(out, 0, len);
            return true;
        }
        uint64_t vcn = offset / cs;
        while (r < rl->count && vcn >= rl->runs[r].vcn + rl->runs[r].length) r++;
        if (r == rl->count || vcn < rl->runs[r].vcn) {
            return false; /* Fuera de los tramos conocidos. */
        }
        const struct run *run = &rl->runs[r];
        uint64_t in_cluster = offset % cs;
        uint64_t avail = (run->vcn + run->length - vcn) * cs - in_cluster;
        uint64_t chunk = len < avail ? len : avail;
        if (offset + chunk > init_size) chunk = init_size - offset;

        if (run->lcn == SPARSE) {
            memset(out, 0, chunk);
        } else if (in_cluster == 0 && chunk >= cs) {
            uint64_t clusters = chunk / cs;
            if (clusters > 64) clusters = 64;
            chunk = clusters * cs;
            if (!read_clusters(v, run->lcn + (vcn - run->vcn), (uint32_t)clusters, out)) return false;
        } else {
            if (!read_clusters(v, run->lcn + (vcn - run->vcn), 1, v->cluster_buf)) return false;
            if (chunk > cs - in_cluster) chunk = cs - in_cluster;
            memcpy(out, v->cluster_buf + in_cluster, chunk);
        }
        out += chunk;
        offset += chunk;
        len -= chunk;
    }
    return true;
}

/* Deshace la "corrección de secuencia": los 2 últimos bytes de cada sector de
 * 512 bytes se guardaron aparte para detectar escrituras a medias. */
static bool apply_fixups(uint8_t *buf, uint32_t size) {
    uint16_t usa_ofs = le16(buf + 4), usa_count = le16(buf + 6);
    if (usa_count == 0 || usa_ofs + usa_count * 2u > size || (usa_count - 1u) * 512 > size) {
        return false;
    }
    uint16_t usn = le16(buf + usa_ofs);
    for (uint32_t i = 1; i < usa_count; i++) {
        uint8_t *end = buf + i * 512 - 2;
        if (le16(end) != usn) return false;
        end[0] = buf[usa_ofs + i * 2];
        end[1] = buf[usa_ofs + i * 2 + 1];
    }
    return true;
}

static bool read_record(struct ntfs_volume *v, uint64_t number, uint8_t *buf) {
    uint64_t offset = number * v->record_size;
    if (offset + v->record_size > v->mft_size
        || !read_runs(v, &v->mft_runs, v->mft_size, offset, v->record_size, buf)) {
        return false;
    }
    if (memcmp(buf, "FILE", 4) != 0 || !apply_fixups(buf, v->record_size)) {
        return false;
    }
    return (le16(buf + 22) & 1) != 0; /* Registro en uso. */
}

/* Recorre los atributos de un registro. Devuelve el siguiente atributo desde
 * *pos que tenga ese tipo (y ese nombre, si name no es NULL), o NULL. */
static const uint8_t *next_attr(struct ntfs_volume *v, const uint8_t *rec, uint32_t *pos, uint32_t type,
                                const uint16_t *name, uint8_t name_len) {
    uint32_t used = le32(rec + 24);
    if (used > v->record_size) used = v->record_size;
    if (*pos == 0) *pos = le16(rec + 20);
    while (*pos + 16 <= used) {
        const uint8_t *a = rec + *pos;
        uint32_t a_type = le32(a), a_len = le32(a + 4);
        if (a_type == ATTR_END || a_len < 16 || *pos + a_len > used) {
            return NULL;
        }
        *pos += a_len;
        if (a_type != type) continue;
        uint8_t n_len = a[9];
        uint16_t n_ofs = le16(a + 10);
        if (name == NULL ? n_len != 0
                         : (n_len != name_len || n_ofs + n_len * 2u > a_len || memcmp(a + n_ofs, name, n_len * 2u) != 0)) {
            continue;
        }
        return a;
    }
    return NULL;
}

/* Añade a out lo que dice un atributo concreto. */
static bool take_attr(struct ntfs_volume *v, const uint8_t *a, struct attr_info *out, bool first) {
    uint32_t a_len = le32(a + 4);
    (void)v;
    if (a[8] == 0) { /* Residente. */
        uint32_t vlen = le32(a + 16);
        uint16_t vofs = le16(a + 20);
        if (vofs + vlen > a_len || !first) return false;
        out->resident = true;
        out->value = kmalloc(vlen ? vlen : 1);
        if (out->value == NULL) return false;
        memcpy(out->value, a + vofs, vlen);
        out->value_len = vlen;
        out->data_size = out->init_size = vlen;
        out->flags = le16(a + 12);
        return true;
    }
    if (a_len < 64) return false;
    uint64_t start_vcn = le64(a + 16);
    uint16_t runs_ofs = le16(a + 32);
    if (runs_ofs >= a_len) return false;
    if (first) {
        out->resident = false;
        out->data_size = le64(a + 48);
        out->init_size = le64(a + 56);
        out->flags = le16(a + 12);
    }
    return decode_runs(a + runs_ofs, a + a_len, start_vcn, &out->rl);
}

static void attr_free(struct attr_info *a) {
    kfree(a->value);
    a->value = NULL;
    runlist_free(&a->rl);
}

/* Busca un atributo de un archivo, también si está repartido en varios
 * registros (lista de atributos, en archivos muy grandes o fragmentados). */
static bool get_attr(struct ntfs_volume *v, uint64_t mft, uint32_t type, const uint16_t *name, uint8_t name_len,
                     struct attr_info *out) {
    memset(out, 0, sizeof(*out));
    uint8_t *rec = kmalloc(v->record_size);
    uint8_t *ext = kmalloc(v->record_size);
    bool found = false, ok = rec != NULL && ext != NULL && read_record(v, mft, rec);

    uint32_t pos = 0;
    const uint8_t *list_attr = ok ? next_attr(v, rec, &pos, ATTR_ATTRIBUTE_LIST, NULL, 0) : NULL;
    if (ok && list_attr == NULL) {
        pos = 0;
        const uint8_t *a = next_attr(v, rec, &pos, type, name, name_len);
        found = a != NULL && take_attr(v, a, out, true);
    } else if (ok) {
        /* Leer la lista y seguir cada entrada del tipo buscado. */
        struct attr_info list;
        memset(&list, 0, sizeof(list));
        uint8_t *data = NULL;
        uint32_t size = 0;
        if (take_attr(v, list_attr, &list, true)) {
            size = (uint32_t)list.data_size;
            if (list.resident) {
                data = list.value;
                list.value = NULL;
            } else if (size <= 1024 * 1024 && (data = kmalloc(size ? size : 1)) != NULL
                       && !read_runs(v, &list.rl, list.init_size, 0, size, data)) {
                kfree(data);
                data = NULL;
            }
        }
        attr_free(&list);
        for (uint32_t off = 0; data != NULL && off + 26 <= size;) {
            const uint8_t *e = data + off;
            uint16_t e_len = le16(e + 4);
            if (e_len < 26 || off + e_len > size) break;
            off += e_len;
            uint8_t n_len = e[6], n_ofs = e[7];
            bool match = le32(e) == type
                && (name == NULL ? n_len == 0
                                 : (n_len == name_len && n_ofs + n_len * 2u <= e_len && memcmp(e + n_ofs, name, n_len * 2u) == 0));
            if (!match) continue;
            uint64_t where = le64(e + 16) & 0xffffffffffffull;
            uint16_t id = le16(e + 24);
            const uint8_t *src = rec;
            if (where != mft) {
                if (!read_record(v, where, ext)) {
                    found = false;
                    break;
                }
                src = ext;
            }
            /* Dentro del registro, el atributo con ese identificador. */
            uint32_t p2 = 0;
            const uint8_t *a;
            while ((a = next_attr(v, src, &p2, type, name, name_len)) != NULL && le16(a + 14) != id) {
            }
            if (a == NULL || !take_attr(v, a, out, !found)) {
                found = false;
                break;
            }
            found = true;
        }
        kfree(data);
    }
    kfree(rec);
    kfree(ext);
    if (!found) {
        attr_free(out);
    }
    return found;
}

static const uint16_t I30[4] = { '$', 'I', '3', '0' };

struct ntfs_volume *ntfs_mount(struct block_device *dev) {
    uint8_t *bs = kmalloc(dev->sector_size >= 512 ? dev->sector_size : 512);
    if (bs == NULL || dev->sector_size < 512 || !block_read(dev, 0, 1, bs)
        || memcmp(bs + 3, "NTFS    ", 8) != 0 || bs[510] != 0x55 || bs[511] != 0xaa) {
        kfree(bs);
        return NULL;
    }
    uint32_t bps = le16(bs + 11);
    uint32_t spc = bs[13];
    if (spc > 0x80) spc = 1u << (256 - spc); /* Clústeres muy grandes: potencia de 2. */
    int8_t rec_clusters = (int8_t)bs[64];
    uint64_t total = le64(bs + 40);
    uint64_t mft_lcn = le64(bs + 48);
    kfree(bs);
    if (bps != dev->sector_size || spc == 0 || (spc & (spc - 1)) != 0 || bps * spc > 2 * 1024 * 1024) {
        return NULL;
    }
    struct ntfs_volume *v = kzalloc(sizeof(*v));
    if (v == NULL) return NULL;
    v->dev = dev;
    v->sector_size = bps;
    v->cluster_size = bps * spc;
    v->sectors_per_cluster = spc;
    v->record_size = rec_clusters > 0 ? (uint32_t)rec_clusters * v->cluster_size : 1u << (-rec_clusters);
    v->total_sectors = total;
    v->cluster_buf = kmalloc(v->cluster_size);
    if (v->cluster_buf == NULL || v->record_size < 512 || v->record_size > 65536 || total > dev->sector_count + 1) {
        goto fail;
    }

    /* El registro 0 es la propia $MFT: de ahí salen sus tramos. Para leerlo
     * basta con un tramo provisional que empiece en mft_lcn. */
    uint32_t rec_clusters_n = (v->record_size + v->cluster_size - 1) / v->cluster_size;
    if (!runlist_add(&v->mft_runs, 0, mft_lcn, rec_clusters_n)) goto fail;
    v->mft_size = v->record_size;
    uint8_t *rec = kmalloc(v->record_size);
    if (rec == NULL || !read_record(v, 0, rec)) {
        kfree(rec);
        goto fail;
    }
    uint32_t pos = 0;
    const uint8_t *data = next_attr(v, rec, &pos, ATTR_DATA, NULL, 0);
    struct attr_info mft;
    memset(&mft, 0, sizeof(mft));
    bool ok = data != NULL && take_attr(v, data, &mft, true) && !mft.resident;
    kfree(rec);
    if (!ok) {
        attr_free(&mft);
        goto fail;
    }
    runlist_free(&v->mft_runs);
    v->mft_runs = mft.rl;
    v->mft_size = mft.data_size;

    /* Etiqueta del volumen. */
    struct attr_info name;
    if (get_attr(v, MFT_RECORD_VOLUME, ATTR_VOLUME_NAME, NULL, 0, &name) && name.resident) {
        utf16_to_utf8((const uint16_t *)name.value, name.value_len / 2, v->label, sizeof(v->label));
        attr_free(&name);
    }
    /* Comprobar que la raíz tiene índice. */
    struct attr_info root;
    if (!get_attr(v, MFT_RECORD_ROOT, ATTR_INDEX_ROOT, I30, 4, &root)) {
        goto fail;
    }
    attr_free(&root);
    return v;

fail:
    runlist_free(&v->mft_runs);
    kfree(v->cluster_buf);
    kfree(v);
    return NULL;
}

const char *ntfs_label(struct ntfs_volume *v) {
    return v->label[0] != '\0' ? v->label : "(sin nombre)";
}

uint64_t ntfs_total_bytes(struct ntfs_volume *v) {
    return v->total_sectors * v->sector_size;
}

/* --- Carpetas --- */

struct walk {
    struct ntfs_volume *v;
    struct attr_info alloc;
    bool has_alloc;
    uint32_t index_size;
    bool (*visit)(const struct ntfs_entry *, void *);
    void *ctx;
    bool stop, error;
};

static void visit_key(struct walk *w, const uint8_t *entry, uint16_t key_len) {
    if (key_len < 66) return;
    const uint8_t *key = entry + 16;
    uint64_t mft = le64(entry) & 0xffffffffffffull;
    uint8_t name_len = key[64], space = key[65];
    if (space == 2 || mft < MFT_FIRST_USER || 66u + name_len * 2u > key_len) {
        return; /* Nombre corto de DOS (hay otro largo), o archivo interno. */
    }
    struct ntfs_entry e;
    utf16_to_utf8((const uint16_t *)(key + 66), name_len, e.name, sizeof(e.name));
    e.mft = mft;
    e.is_dir = (le32(key + 56) & 0x10000000) != 0;
    e.size = e.is_dir ? 0 : le64(key + 48);
    if (!w->visit(&e, w->ctx)) {
        w->stop = true;
    }
}

static void walk_node(struct walk *w, const uint8_t *start, const uint8_t *end, int depth);

static void walk_block(struct walk *w, uint64_t vcn, int depth) {
    if (!w->has_alloc || depth > MAX_TREE_DEPTH) {
        w->error = true;
        return;
    }
    uint64_t offset = w->index_size >= w->v->cluster_size ? vcn * w->v->cluster_size : vcn * 512;
    uint8_t *buf = kmalloc(w->index_size);
    if (buf == NULL || offset + w->index_size > w->alloc.data_size
        || !read_runs(w->v, &w->alloc.rl, w->alloc.init_size, offset, w->index_size, buf)
        || memcmp(buf, "INDX", 4) != 0 || !apply_fixups(buf, w->index_size)) {
        w->error = true;
        kfree(buf);
        return;
    }
    const uint8_t *node = buf + 24;
    uint32_t first = le32(node), used = le32(node + 4);
    if (24 + used <= w->index_size && first < used) {
        walk_node(w, node + first, node + used, depth);
    } else {
        w->error = true;
    }
    kfree(buf);
}

/* Entradas de un nodo del árbol, en orden: antes de cada una, su subárbol. */
static void walk_node(struct walk *w, const uint8_t *p, const uint8_t *end, int depth) {
    while (!w->stop && !w->error && p + 16 <= end) {
        uint16_t len = le16(p + 8), key_len = le16(p + 10), flags = le16(p + 12);
        if (len < 16 || p + len > end || 16u + key_len > len) {
            w->error = true;
            return;
        }
        if (flags & 1) { /* Tiene subnodo: su número de bloque va al final. */
            if (len < 24) {
                w->error = true;
                return;
            }
            walk_block(w, le64(p + len - 8), depth + 1);
        }
        if (flags & 2) { /* Última entrada (sin nombre). */
            return;
        }
        if (!w->stop && !w->error) {
            visit_key(w, p, key_len);
        }
        p += len;
    }
}

static bool list_dir(struct ntfs_volume *v, uint64_t mft,
                     bool (*visit)(const struct ntfs_entry *, void *), void *ctx) {
    struct attr_info root;
    if (!get_attr(v, mft, ATTR_INDEX_ROOT, I30, 4, &root) || !root.resident || root.value_len < 32) {
        if (root.value != NULL || root.rl.runs != NULL) attr_free(&root);
        return false;
    }
    struct walk w;
    memset(&w, 0, sizeof(w));
    w.v = v;
    w.visit = visit;
    w.ctx = ctx;
    w.index_size = le32(root.value + 8);
    w.has_alloc = get_attr(v, mft, ATTR_INDEX_ALLOCATION, I30, 4, &w.alloc) && !w.alloc.resident;
    if (w.index_size < 512 || w.index_size > 65536) {
        w.error = true;
    } else {
        const uint8_t *node = root.value + 16;
        uint32_t first = le32(node), used = le32(node + 4);
        if (16 + used <= root.value_len && first < used) {
            walk_node(&w, node + first, node + used, 0);
        } else {
            w.error = true;
        }
    }
    attr_free(&root);
    attr_free(&w.alloc);
    return !w.error;
}

bool ntfs_list(struct ntfs_volume *v, const struct ntfs_entry *dir,
               bool (*visit)(const struct ntfs_entry *, void *), void *ctx) {
    if (dir != NULL && !dir->is_dir) return false;
    return list_dir(v, dir != NULL ? dir->mft : MFT_RECORD_ROOT, visit, ctx);
}

struct find_ctx {
    const char *want;
    size_t len;
    struct ntfs_entry *out;
    bool found;
};

static bool find_visit(const struct ntfs_entry *e, void *ctx) {
    struct find_ctx *f = ctx;
    if (name_equal(e->name, f->want, f->len)) {
        *f->out = *e;
        f->found = true;
        return false;
    }
    return true;
}

bool ntfs_lookup(struct ntfs_volume *v, const char *path, struct ntfs_entry *out) {
    struct ntfs_entry cur;
    memset(&cur, 0, sizeof(cur));
    cur.name[0] = '/';
    cur.is_dir = true;
    cur.mft = MFT_RECORD_ROOT;
    while (*path == '/') path++;
    while (*path != '\0') {
        if (!cur.is_dir) return false;
        const char *end = path;
        while (*end != '\0' && *end != '/') end++;
        struct ntfs_entry next;
        struct find_ctx f = { path, (size_t)(end - path), &next, false };
        if (!list_dir(v, cur.mft, find_visit, &f) || !f.found) return false;
        cur = next;
        path = end;
        while (*path == '/') path++;
    }
    if (!cur.is_dir) {
        /* El tamaño del índice puede estar desactualizado: el de $DATA manda. */
        struct attr_info data;
        if (get_attr(v, cur.mft, ATTR_DATA, NULL, 0, &data)) {
            cur.size = data.data_size;
            attr_free(&data);
        }
    }
    *out = cur;
    return true;
}

int64_t ntfs_read(struct ntfs_volume *v, const struct ntfs_entry *file, uint64_t offset, void *buf, uint64_t len) {
    if (file->is_dir) return -1;
    struct attr_info data;
    if (!get_attr(v, file->mft, ATTR_DATA, NULL, 0, &data)) return -1;
    int64_t ret = -1;
    if (data.flags & (ATTR_FLAG_COMPRESSED | ATTR_FLAG_ENCRYPTED)) {
        goto out;
    }
    if (offset >= data.data_size) {
        ret = 0;
        goto out;
    }
    if (len > data.data_size - offset) len = data.data_size - offset;
    if (data.resident) {
        memcpy(buf, data.value + offset, len);
        ret = (int64_t)len;
    } else if (read_runs(v, &data.rl, data.init_size, offset, len, buf)) {
        ret = (int64_t)len;
    }
out:
    attr_free(&data);
    return ret;
}
