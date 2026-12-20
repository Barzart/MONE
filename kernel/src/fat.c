/* SPDX-License-Identifier: GPL-2.0-or-later */
/* FAT12/16/32 con nombres largos (VFAT).
 *
 * Una carpeta se ve como una lista de "ranuras" de 32 bytes. Un archivo ocupa
 * una ranura con su nombre corto (8.3) y sus datos, precedida, si hace falta,
 * por varias ranuras con trozos del nombre largo en UTF-16. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "block.h"
#include "console.h"
#include "fat.h"
#include "heap.h"
#include "rtc.h"
#include "utf8.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);

enum fat_type { FAT12, FAT16, FAT32 };

#define ATTR_READ_ONLY 0x01
#define ATTR_VOLUME_ID 0x08
#define ATTR_DIRECTORY 0x10
#define ATTR_ARCHIVE   0x20
#define ATTR_LFN       0x0f

#define MAX_DIR_SLOTS  65536  /* Límite de la especificación (2 MiB por carpeta). */

struct fat_volume {
    struct block_device *dev;
    enum fat_type type;
    uint32_t bytes_per_sector;
    uint32_t sectors_per_cluster;
    uint32_t cluster_bytes;
    uint32_t fat_start;          /* Primer sector de la primera tabla FAT. */
    uint32_t fat_sectors;
    uint32_t num_fats;
    int active_fat;              /* -1: todas las copias iguales (lo normal). */
    uint32_t root_start;         /* FAT12/16: sector del directorio raíz. */
    uint32_t root_sectors;
    uint32_t root_cluster;       /* FAT32: primer clúster de la raíz. */
    uint32_t data_start;
    uint32_t cluster_count;
    uint64_t total_sectors;
    uint32_t fsinfo_sector;      /* FAT32; 0 si no hay. */
    bool fsinfo_cleared;
    uint32_t free_hint;
    char label[12];
    /* Caché de un sector de la tabla FAT (relativo al inicio de la tabla). */
    uint32_t cached_fat_sector;
    bool fat_dirty;
    uint8_t *fat_cache;
    uint8_t *sector_buf;
    uint8_t *cluster_buf;
};

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

struct fat_volume *fat_mount(struct block_device *dev) {
    if (dev->sector_size != 512) {
        return NULL;
    }
    uint8_t *bs = kmalloc(512);
    if (bs == NULL || !block_read(dev, 0, 1, bs)) {
        kfree(bs);
        return NULL;
    }
    uint32_t bps = le16(bs + 11);
    uint32_t spc = bs[13];
    uint32_t reserved = le16(bs + 14);
    uint32_t fats = bs[16];
    uint32_t root_entries = le16(bs + 17);
    uint32_t total16 = le16(bs + 19);
    uint32_t fat16_size = le16(bs + 22);
    uint32_t total32 = le32(bs + 32);
    uint32_t fat32_size = le32(bs + 36);

    bool valid = bs[510] == 0x55 && bs[511] == 0xaa && bps == 512
              && spc != 0 && (spc & (spc - 1)) == 0 && reserved != 0 && fats != 0;
    if (!valid) {
        kfree(bs);
        return NULL;
    }

    struct fat_volume *v = kzalloc(sizeof(*v));
    v->dev = dev;
    v->bytes_per_sector = bps;
    v->sectors_per_cluster = spc;
    v->cluster_bytes = bps * spc;
    v->fat_start = reserved;
    v->num_fats = fats;
    v->active_fat = -1;
    v->fat_sectors = fat16_size != 0 ? fat16_size : fat32_size;
    v->total_sectors = total16 != 0 ? total16 : total32;
    v->root_sectors = (root_entries * 32 + bps - 1) / bps;
    v->root_start = reserved + fats * v->fat_sectors;
    v->data_start = v->root_start + v->root_sectors;
    if (v->fat_sectors == 0 || v->total_sectors <= v->data_start || v->total_sectors > dev->sector_count) {
        kfree(v);
        kfree(bs);
        return NULL;
    }
    v->cluster_count = (uint32_t)((v->total_sectors - v->data_start) / spc);
    if (v->cluster_count < 4085) {
        v->type = FAT12;
    } else if (v->cluster_count < 65525) {
        v->type = FAT16;
    } else {
        v->type = FAT32;
        v->root_cluster = le32(bs + 44);
        uint16_t ext_flags = le16(bs + 40);
        if (ext_flags & 0x80) {
            v->active_fat = ext_flags & 0x0f; /* Solo una copia de la FAT está en uso. */
        }
        uint16_t fsinfo = le16(bs + 48);
        v->fsinfo_sector = (fsinfo != 0 && fsinfo != 0xffff && fsinfo < reserved) ? fsinfo : 0;
    }
    /* La tabla debe poder describir todos los clústeres. */
    uint64_t fat_bits = v->type == FAT12 ? 12 : v->type == FAT16 ? 16 : 32;
    if ((uint64_t)v->fat_sectors * 512 * 8 / fat_bits < (uint64_t)v->cluster_count + 2) {
        kfree(v);
        kfree(bs);
        return NULL;
    }

    const uint8_t *label = v->type == FAT32 ? bs + 71 : bs + 43;
    memcpy(v->label, label, 11);
    v->label[11] = '\0';
    for (int i = 10; i >= 0 && v->label[i] == ' '; i--) {
        v->label[i] = '\0';
    }

    v->free_hint = 2;
    v->fat_cache = kmalloc(512);
    v->sector_buf = kmalloc(512);
    v->cluster_buf = kmalloc(v->cluster_bytes);
    v->cached_fat_sector = 0xffffffff;
    kfree(bs);
    if (v->fat_cache == NULL || v->sector_buf == NULL || v->cluster_buf == NULL) {
        return NULL;
    }
    return v;
}

const char *fat_label(struct fat_volume *v) {
    return v->label[0] != '\0' && memcmp(v->label, "NO NAME", 7) != 0 ? v->label : "(sin nombre)";
}

const char *fat_type_name(struct fat_volume *v) {
    return v->type == FAT32 ? "FAT32" : v->type == FAT16 ? "FAT16" : "FAT12";
}

uint64_t fat_total_bytes(struct fat_volume *v) {
    return v->total_sectors * v->bytes_per_sector;
}

const char *fat_error_text(int err) {
    switch (err) {
    case FAT_OK:            return "correcto";
    case FAT_ERR_IO:        return "error de lectura o escritura en el disco";
    case FAT_ERR_NOT_FOUND: return "no existe";
    case FAT_ERR_EXISTS:    return "ya existe";
    case FAT_ERR_NOT_DIR:   return "no es una carpeta";
    case FAT_ERR_IS_DIR:    return "es una carpeta";
    case FAT_ERR_NOT_EMPTY: return "la carpeta no esta vacia";
    case FAT_ERR_FULL:      return "no queda espacio";
    case FAT_ERR_BAD_NAME:  return "nombre no valido";
    case FAT_ERR_TOO_BIG:   return "el archivo seria demasiado grande para FAT";
    case FAT_ERR_INVALID:   return "operacion no valida";
    case FAT_ERR_READ_ONLY: return "el disco es de solo lectura";
    case FAT_ERR_PROTECTED: return "es parte del sistema y esta protegido contra cambios";
    case FAT_ERR_DENIED:    return "no tienes permiso (es de otro usuario o solo para administradores)";
    default:                return "error desconocido";
    }
}

/* --- Tabla FAT --- */

static uint32_t fat_read_base(struct fat_volume *v) {
    return v->fat_start + (v->active_fat >= 0 ? (uint32_t)v->active_fat * v->fat_sectors : 0);
}

static bool fat_flush(struct fat_volume *v) {
    if (!v->fat_dirty) {
        return true;
    }
    bool ok = true;
    for (uint32_t copy = 0; copy < v->num_fats; copy++) {
        if (v->active_fat >= 0 && copy != (uint32_t)v->active_fat) {
            continue;
        }
        uint32_t lba = v->fat_start + copy * v->fat_sectors + v->cached_fat_sector;
        ok = block_write(v->dev, lba, 1, v->fat_cache) && ok;
    }
    v->fat_dirty = false;
    return ok;
}

static bool fat_load(struct fat_volume *v, uint32_t sector) {
    if (sector == v->cached_fat_sector) {
        return true;
    }
    if (sector >= v->fat_sectors || !fat_flush(v)) {
        return false;
    }
    if (!block_read(v->dev, fat_read_base(v) + sector, 1, v->fat_cache)) {
        v->cached_fat_sector = 0xffffffff;
        return false;
    }
    v->cached_fat_sector = sector;
    return true;
}

static bool fat_byte(struct fat_volume *v, uint32_t offset, uint8_t *out) {
    if (!fat_load(v, offset / 512)) return false;
    *out = v->fat_cache[offset % 512];
    return true;
}

static bool fat_set_byte(struct fat_volume *v, uint32_t offset, uint8_t value) {
    if (!fat_load(v, offset / 512)) return false;
    v->fat_cache[offset % 512] = value;
    v->fat_dirty = true;
    return true;
}

/* Valor crudo de la tabla para un clúster. */
static bool get_fat(struct fat_volume *v, uint32_t cluster, uint32_t *value) {
    uint8_t b[4];
    switch (v->type) {
    case FAT12: {
        uint32_t off = cluster + cluster / 2;
        if (!fat_byte(v, off, &b[0]) || !fat_byte(v, off + 1, &b[1])) return false;
        uint32_t raw = (uint32_t)(b[0] | (b[1] << 8));
        *value = (cluster & 1) ? raw >> 4 : raw & 0xfff;
        return true;
    }
    case FAT16:
        for (int i = 0; i < 2; i++) if (!fat_byte(v, cluster * 2 + i, &b[i])) return false;
        *value = le16(b);
        return true;
    case FAT32:
        for (int i = 0; i < 4; i++) if (!fat_byte(v, cluster * 4 + i, &b[i])) return false;
        *value = le32(b) & 0x0fffffff;
        return true;
    }
    return false;
}

static bool set_fat(struct fat_volume *v, uint32_t cluster, uint32_t value) {
    uint8_t b[4];
    switch (v->type) {
    case FAT12: {
        uint32_t off = cluster + cluster / 2;
        if (!fat_byte(v, off, &b[0]) || !fat_byte(v, off + 1, &b[1])) return false;
        if (cluster & 1) {
            b[0] = (uint8_t)((b[0] & 0x0f) | ((value << 4) & 0xf0));
            b[1] = (uint8_t)(value >> 4);
        } else {
            b[0] = (uint8_t)value;
            b[1] = (uint8_t)((b[1] & 0xf0) | ((value >> 8) & 0x0f));
        }
        return fat_set_byte(v, off, b[0]) && fat_set_byte(v, off + 1, b[1]);
    }
    case FAT16:
        return fat_set_byte(v, cluster * 2, (uint8_t)value) && fat_set_byte(v, cluster * 2 + 1, (uint8_t)(value >> 8));
    case FAT32: {
        uint8_t top;
        if (!fat_byte(v, cluster * 4 + 3, &top)) return false;
        value = (value & 0x0fffffff) | ((uint32_t)(top & 0xf0) << 24); /* Los 4 bits altos se conservan. */
        for (int i = 0; i < 4; i++) {
            if (!fat_set_byte(v, cluster * 4 + (uint32_t)i, (uint8_t)(value >> (8 * i)))) return false;
        }
        return true;
    }
    }
    return false;
}

static uint32_t end_of_chain(struct fat_volume *v) {
    return v->type == FAT12 ? 0xfff : v->type == FAT16 ? 0xffff : 0x0fffffff;
}

static bool valid_cluster(struct fat_volume *v, uint32_t cluster) {
    return cluster >= 2 && cluster < v->cluster_count + 2;
}

/* Siguiente clúster de la cadena; 0 si es el final o hay un error. */
static uint32_t next_cluster(struct fat_volume *v, uint32_t cluster) {
    uint32_t value;
    if (!get_fat(v, cluster, &value) || !valid_cluster(v, value)) {
        return 0;
    }
    return value;
}

static uint64_t cluster_lba(struct fat_volume *v, uint32_t cluster) {
    return v->data_start + (uint64_t)(cluster - 2) * v->sectors_per_cluster;
}

static bool read_cluster(struct fat_volume *v, uint32_t cluster, void *buf) {
    return block_read(v->dev, cluster_lba(v, cluster), v->sectors_per_cluster, buf);
}

static bool write_cluster(struct fat_volume *v, uint32_t cluster, const void *buf) {
    return block_write(v->dev, cluster_lba(v, cluster), v->sectors_per_cluster, buf);
}

uint64_t fat_free_bytes(struct fat_volume *v) {
    uint64_t free = 0;
    for (uint32_t c = 2; c < v->cluster_count + 2; c++) {
        uint32_t value;
        if (!get_fat(v, c, &value)) break;
        if (value == 0) free++;
    }
    return free * v->cluster_bytes;
}

/* Antes del primer cambio: el contador de espacio libre de FAT32 (FSInfo)
 * deja de ser fiable, así que se marca como desconocido. */
static bool begin_change(struct fat_volume *v) {
    if (v->type != FAT32 || v->fsinfo_sector == 0 || v->fsinfo_cleared) {
        return true;
    }
    if (!block_read(v->dev, v->fsinfo_sector, 1, v->sector_buf)) {
        return false;
    }
    if (le32(v->sector_buf) == 0x41615252 && le32(v->sector_buf + 484) == 0x61417272) {
        put32(v->sector_buf + 488, 0xffffffff);
        put32(v->sector_buf + 492, 0xffffffff);
        if (!block_write(v->dev, v->fsinfo_sector, 1, v->sector_buf)) {
            return false;
        }
    }
    v->fsinfo_cleared = true;
    return true;
}

/* Reserva un clúster libre y lo marca como final de cadena. 0 si no queda. */
static uint32_t alloc_cluster(struct fat_volume *v, bool zero) {
    for (uint32_t i = 0; i < v->cluster_count; i++) {
        uint32_t c = 2 + (v->free_hint - 2 + i) % v->cluster_count;
        uint32_t value;
        if (!get_fat(v, c, &value)) {
            return 0;
        }
        if (value != 0) {
            continue;
        }
        if (!set_fat(v, c, end_of_chain(v))) {
            return 0;
        }
        v->free_hint = c + 1 < v->cluster_count + 2 ? c + 1 : 2;
        if (zero) {
            memset(v->cluster_buf, 0, v->cluster_bytes);
            if (!write_cluster(v, c, v->cluster_buf)) {
                set_fat(v, c, 0);
                return 0;
            }
        }
        return c;
    }
    return 0;
}

static void free_chain(struct fat_volume *v, uint32_t cluster) {
    for (uint32_t guard = 0; valid_cluster(v, cluster) && guard < v->cluster_count; guard++) {
        uint32_t next;
        if (!get_fat(v, cluster, &next) || !set_fat(v, cluster, 0)) {
            return;
        }
        if (cluster < v->free_hint) {
            v->free_hint = cluster;
        }
        cluster = next;
    }
}

/* --- Ranuras de carpeta --- */

static uint32_t root_start_cluster(struct fat_volume *v) {
    return v->type == FAT32 ? v->root_cluster : 0;
}

/* Primer clúster de una carpeta; 0 es la raíz fija de FAT12/16. */
static uint32_t dir_start(struct fat_volume *v, const struct fat_entry *dir) {
    if (dir == NULL || dir->first_cluster == 0) {
        return root_start_cluster(v);
    }
    return dir->first_cluster;
}

static bool slot_location(struct fat_volume *v, uint32_t dir, uint32_t slot, uint64_t *lba, uint32_t *offset) {
    uint32_t sector = slot / 16;
    *offset = (slot % 16) * 32;
    if (dir == 0) {
        if (sector >= v->root_sectors) return false;
        *lba = v->root_start + sector;
        return true;
    }
    uint32_t cluster = dir;
    for (uint32_t i = 0; i < sector / v->sectors_per_cluster; i++) {
        cluster = next_cluster(v, cluster);
        if (cluster == 0) return false;
    }
    *lba = cluster_lba(v, cluster) + sector % v->sectors_per_cluster;
    return true;
}

static bool read_slot(struct fat_volume *v, uint32_t dir, uint32_t slot, uint8_t out[32]) {
    uint64_t lba;
    uint32_t off;
    if (!slot_location(v, dir, slot, &lba, &off) || !block_read(v->dev, lba, 1, v->sector_buf)) {
        return false;
    }
    memcpy(out, v->sector_buf + off, 32);
    return true;
}

static bool write_slot(struct fat_volume *v, uint32_t dir, uint32_t slot, const uint8_t data[32]) {
    uint64_t lba;
    uint32_t off;
    if (!slot_location(v, dir, slot, &lba, &off) || !block_read(v->dev, lba, 1, v->sector_buf)) {
        return false;
    }
    memcpy(v->sector_buf + off, data, 32);
    return block_write(v->dev, lba, 1, v->sector_buf);
}

/* --- Nombres --- */

static void short_name(const uint8_t *e, char *out) {
    size_t pos = 0;
    bool lower_name = e[12] & 0x08, lower_ext = e[12] & 0x10;
    for (int i = 0; i < 8 && e[i] != ' '; i++) {
        uint8_t c = (i == 0 && e[0] == 0x05) ? 0xe5 : e[i];
        if (lower_name && c >= 'A' && c <= 'Z') c = (uint8_t)(c + 32);
        utf8_put(out, FAT_NAME_MAX, &pos, c < 0x80 ? c : '_'); /* Página de códigos desconocida. */
    }
    if (e[8] != ' ') {
        out[pos++] = '.';
        for (int i = 8; i < 11 && e[i] != ' '; i++) {
            uint8_t c = e[i];
            if (lower_ext && c >= 'A' && c <= 'Z') c = (uint8_t)(c + 32);
            utf8_put(out, FAT_NAME_MAX, &pos, c < 0x80 ? c : '_');
        }
    }
    out[pos] = '\0';
}

static uint8_t short_checksum(const uint8_t *name11) {
    uint8_t sum = 0;
    for (int i = 0; i < 11; i++) {
        sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + name11[i]);
    }
    return sum;
}

static const int lfn_offsets[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };

/* Recorre las entradas de un directorio, juntando los nombres largos. */
struct dir_walk {
    uint16_t lfn[260];
    bool lfn_valid;
    uint8_t lfn_checksum;
    uint32_t lfn_start;
    uint32_t dir;
    bool fat32;
};

static void handle_entry(struct dir_walk *w, const uint8_t *e, uint32_t slot,
                         bool (*visit)(const struct fat_entry *, void *), void *ctx, bool *stop) {
    if (e[0] == 0x00) {
        *stop = true;
        return;
    }
    if (e[0] == 0xe5) {
        w->lfn_valid = false;
        return;
    }
    if (e[11] == ATTR_LFN) { /* Trozo de nombre largo. */
        int seq = e[0] & 0x1f;
        if (seq < 1 || seq > 20) {
            w->lfn_valid = false;
            return;
        }
        if (e[0] & 0x40) {
            for (int i = 0; i < 260; i++) w->lfn[i] = 0;
            w->lfn_valid = true;
            w->lfn_checksum = e[13];
            w->lfn_start = slot;
        } else if (!w->lfn_valid || e[13] != w->lfn_checksum) {
            w->lfn_valid = false;
            return;
        }
        for (int i = 0; i < 13; i++) {
            w->lfn[(seq - 1) * 13 + i] = le16(e + lfn_offsets[i]);
        }
        return;
    }
    if (e[11] & ATTR_VOLUME_ID) { /* Etiqueta del volumen. */
        w->lfn_valid = false;
        return;
    }

    struct fat_entry entry;
    bool use_lfn = w->lfn_valid && w->lfn_checksum == short_checksum(e);
    if (use_lfn) {
        int len = 0;
        while (len < 260 && w->lfn[len] != 0 && w->lfn[len] != 0xffff) len++;
        utf16_to_utf8(w->lfn, (size_t)len, entry.name, FAT_NAME_MAX);
    } else {
        short_name(e, entry.name);
    }
    w->lfn_valid = false;
    entry.is_dir = (e[11] & ATTR_DIRECTORY) != 0;
    entry.size = entry.is_dir ? 0 : le32(e + 28);
    entry.first_cluster = (w->fat32 ? (uint32_t)le16(e + 20) << 16 : 0) | le16(e + 26);
    entry.has_dirent = true;
    entry.dir_cluster = w->dir;
    entry.slot_first = use_lfn ? w->lfn_start : slot;
    entry.slot_short = slot;
    if (entry.name[0] == '.' && (entry.name[1] == '\0' || (entry.name[1] == '.' && entry.name[2] == '\0'))) {
        return; /* Omitir "." y "..". */
    }
    if (!visit(&entry, ctx)) {
        *stop = true;
    }
}

bool fat_list(struct fat_volume *v, const struct fat_entry *dir,
              bool (*visit)(const struct fat_entry *, void *), void *ctx) {
    if (dir != NULL && !dir->is_dir) {
        return false;
    }
    struct dir_walk *w = kzalloc(sizeof(*w));
    if (w == NULL) return false;
    bool stop = false, ok = true;
    uint32_t cluster = dir_start(v, dir);
    w->dir = cluster;
    w->fat32 = v->type == FAT32;
    uint32_t slot = 0;

    if (cluster == 0) {
        /* Raíz fija de FAT12/16. */
        for (uint32_t s = 0; s < v->root_sectors && !stop && ok; s++) {
            ok = block_read(v->dev, v->root_start + s, 1, v->cluster_buf);
            for (uint32_t i = 0; ok && i < 512 && !stop; i += 32, slot++) {
                handle_entry(w, v->cluster_buf + i, slot, visit, ctx, &stop);
            }
        }
    } else {
        for (uint32_t guard = 0; cluster != 0 && !stop && ok && guard < v->cluster_count; guard++) {
            ok = read_cluster(v, cluster, v->cluster_buf);
            for (uint32_t i = 0; ok && i < v->cluster_bytes && !stop; i += 32, slot++) {
                handle_entry(w, v->cluster_buf + i, slot, visit, ctx, &stop);
            }
            cluster = next_cluster(v, cluster);
        }
    }
    kfree(w);
    return ok;
}

struct find_ctx {
    const char *want;
    size_t want_len;
    struct fat_entry *out;
    bool found;
};

static bool find_visit(const struct fat_entry *e, void *ctx) {
    struct find_ctx *f = ctx;
    if (name_equal(e->name, f->want, f->want_len)) {
        *f->out = *e;
        f->found = true;
        return false;
    }
    return true;
}

static void root_entry(struct fat_volume *v, struct fat_entry *out) {
    memset(out, 0, sizeof(*out));
    out->name[0] = '/';
    out->is_dir = true;
    out->first_cluster = root_start_cluster(v);
}

/* Busca un nombre (de longitud len) dentro de una carpeta. */
static int find_in(struct fat_volume *v, const struct fat_entry *dir, const char *name, size_t len,
                   struct fat_entry *out) {
    struct find_ctx f = { name, len, out, false };
    if (!fat_list(v, dir, find_visit, &f)) {
        return FAT_ERR_IO;
    }
    return f.found ? FAT_OK : FAT_ERR_NOT_FOUND;
}

static int lookup(struct fat_volume *v, const char *path, struct fat_entry *out) {
    struct fat_entry current;
    root_entry(v, &current);
    while (*path == '/') path++;
    while (*path != '\0') {
        if (!current.is_dir) return FAT_ERR_NOT_DIR;
        const char *end = path;
        while (*end != '\0' && *end != '/') end++;
        struct fat_entry next;
        int err = find_in(v, &current, path, (size_t)(end - path), &next);
        if (err != FAT_OK) return err;
        current = next;
        path = end;
        while (*path == '/') path++;
    }
    *out = current;
    return FAT_OK;
}

bool fat_lookup(struct fat_volume *v, const char *path, struct fat_entry *out) {
    return lookup(v, path, out) == FAT_OK;
}

int64_t fat_read(struct fat_volume *v, const struct fat_entry *file, uint64_t offset, void *buf, uint64_t len) {
    if (file->is_dir) return -1;
    if (offset >= file->size) return 0;
    if (len > file->size - offset) len = file->size - offset;

    uint8_t *out = buf;
    uint64_t done = 0;
    uint32_t cluster = file->first_cluster;
    uint64_t skip = offset / v->cluster_bytes;
    for (uint64_t i = 0; i < skip && cluster != 0; i++) {
        cluster = next_cluster(v, cluster);
    }
    uint64_t pos = offset % v->cluster_bytes;
    while (done < len && valid_cluster(v, cluster)) {
        uint64_t chunk = v->cluster_bytes - pos;
        if (chunk > len - done) chunk = len - done;
        if (pos == 0 && chunk == v->cluster_bytes) {
            if (!read_cluster(v, cluster, out + done)) return -1;
        } else {
            if (!read_cluster(v, cluster, v->cluster_buf)) return -1;
            memcpy(out + done, v->cluster_buf + pos, chunk);
        }
        done += chunk;
        pos = 0;
        cluster = next_cluster(v, cluster);
    }
    return done == len ? (int64_t)done : -1;
}

/* --- Escritura --- */

static void fat_timestamp(uint16_t *date, uint16_t *time) {
    struct rtc_time t;
    if (!rtc_read(&t) || t.year < 1980 || t.year > 2107) {
        *date = (1 << 5) | 1; /* 1 de enero de 1980. */
        *time = 0;
        return;
    }
    *date = (uint16_t)(((t.year - 1980) << 9) | (t.month << 5) | t.day);
    *time = (uint16_t)((t.hour << 11) | (t.minute << 5) | (t.second / 2));
}

/* Separa "/a/b/c" en carpeta "/a/b" (se busca) y nombre "c". */
static int split_parent(struct fat_volume *v, const char *path, struct fat_entry *parent,
                        const char **name, size_t *name_len) {
    const char *end = path;
    while (*end != '\0') end++;
    while (end > path && end[-1] == '/') end--;
    const char *start = end;
    while (start > path && start[-1] != '/') start--;
    if (start == end) {
        return FAT_ERR_BAD_NAME; /* La raíz, o una ruta vacía. */
    }
    *name = start;
    *name_len = (size_t)(end - start);

    struct fat_entry current;
    root_entry(v, &current);
    const char *p = path;
    while (*p == '/') p++;
    while (p < start) {
        const char *seg = p;
        while (*p != '/') p++;
        struct fat_entry next;
        int err = find_in(v, &current, seg, (size_t)(p - seg), &next);
        if (err != FAT_OK) return err;
        if (!next.is_dir) return FAT_ERR_NOT_DIR;
        current = next;
        while (*p == '/') p++;
    }
    *parent = current;
    return FAT_OK;
}

/* Pasa el nombre a UTF-16 y comprueba que sea válido en FAT. Devuelve su longitud o -1. */
static int name_to_utf16(const char *name, size_t len, uint16_t out[256]) {
    const char *p = name, *end = name + len;
    int n = 0;
    if (len == 0 || (len == 1 && name[0] == '.') || (len == 2 && name[0] == '.' && name[1] == '.')) {
        return -1;
    }
    if (name[len - 1] == ' ' || name[len - 1] == '.') {
        return -1; /* Windows no permite terminar en espacio ni en punto. */
    }
    while (p < end) {
        uint32_t c = utf8_next(&p);
        if (c < 0x20 || c == 0x7f || c == '"' || c == '*' || c == '/' || c == ':' || c == '<'
            || c == '>' || c == '?' || c == '\\' || c == '|' || (c >= 0xd800 && c < 0xe000) || c > 0x10ffff) {
            return -1;
        }
        if (c >= 0x10000) {
            if (n + 2 > 255) return -1;
            c -= 0x10000;
            out[n++] = (uint16_t)(0xd800 + (c >> 10));
            out[n++] = (uint16_t)(0xdc00 + (c & 0x3ff));
        } else {
            if (n + 1 > 255) return -1;
            out[n++] = (uint16_t)c;
        }
    }
    return n;
}

static bool short_char_ok(uint16_t c) {
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return true;
    const char *extra = "!#$%&'()-@^_`{}~";
    for (const char *e = extra; *e != '\0'; e++) {
        if (c == (uint16_t)*e) return true;
    }
    return false;
}

/* Si el nombre ya es un 8.3 válido en mayúsculas, no hace falta nombre largo. */
static bool exact_short_name(const uint16_t *u, int n, uint8_t name11[11]) {
    memset(name11, ' ', 11);
    int i = 0, b = 0;
    for (; i < n && u[i] != '.'; i++) {
        if (b == 8 || !short_char_ok(u[i])) return false;
        name11[b++] = (uint8_t)u[i];
    }
    if (b == 0) return false;
    if (i < n) {
        i++; /* El punto. */
        int x = 0;
        for (; i < n; i++) {
            if (x == 3 || !short_char_ok(u[i])) return false;
            name11[8 + x++] = (uint8_t)u[i];
        }
        if (x == 0) return false;
    }
    return true;
}

/* ¿Ya hay en la carpeta una entrada con ese nombre corto? */
static int short_exists(struct fat_volume *v, uint32_t dir, const uint8_t name11[11], bool *exists) {
    uint8_t e[32];
    *exists = false;
    for (uint32_t slot = 0; slot < MAX_DIR_SLOTS; slot++) {
        if (!read_slot(v, dir, slot, e)) {
            return FAT_OK; /* Fin de la carpeta. */
        }
        if (e[0] == 0x00) return FAT_OK;
        if (e[0] == 0xe5 || e[11] == ATTR_LFN) continue;
        if (memcmp(e, name11, 11) == 0) {
            *exists = true;
            return FAT_OK;
        }
    }
    return FAT_OK;
}

/* Nombre corto de alias, como "NOTASD~1.TXT". */
static int make_alias(struct fat_volume *v, uint32_t dir, const uint16_t *u, int n, uint8_t name11[11]) {
    int dot = -1;
    for (int i = 0; i < n; i++) {
        if (u[i] == '.') dot = i;
    }
    char base[8], ext[3];
    int nb = 0, nx = 0;
    for (int i = 0; i < (dot >= 0 ? dot : n) && nb < 8; i++) {
        uint16_t c = u[i];
        if (c == ' ' || c == '.') continue;
        if (c >= 'a' && c <= 'z') c = (uint16_t)(c - 32);
        base[nb++] = short_char_ok(c) ? (char)c : '_';
    }
    for (int i = dot + 1; dot >= 0 && i < n && nx < 3; i++) {
        uint16_t c = u[i];
        if (c == ' ') continue;
        if (c >= 'a' && c <= 'z') c = (uint16_t)(c - 32);
        ext[nx++] = short_char_ok(c) ? (char)c : '_';
    }
    if (nb == 0) {
        base[nb++] = '_';
    }
    for (uint32_t num = 1; num < 1000000; num++) {
        char tail[8];
        int nt = 0;
        char digits[7];
        int nd = 0;
        for (uint32_t x = num; x != 0; x /= 10) digits[nd++] = (char)('0' + x % 10);
        tail[nt++] = '~';
        while (nd > 0) tail[nt++] = digits[--nd];
        int keep = nb < 8 - nt ? nb : 8 - nt;
        memset(name11, ' ', 11);
        for (int i = 0; i < keep; i++) name11[i] = (uint8_t)base[i];
        for (int i = 0; i < nt; i++) name11[keep + i] = (uint8_t)tail[i];
        for (int i = 0; i < nx; i++) name11[8 + i] = (uint8_t)ext[i];
        bool exists;
        int err = short_exists(v, dir, name11, &exists);
        if (err != FAT_OK) return err;
        if (!exists) return FAT_OK;
    }
    return FAT_ERR_FULL;
}

/* Añade un clúster vacío al final de una carpeta. */
static int extend_dir(struct fat_volume *v, uint32_t dir) {
    if (dir == 0) {
        return FAT_ERR_FULL; /* La raíz de FAT12/16 tiene tamaño fijo. */
    }
    uint32_t last = dir;
    for (uint32_t guard = 0; guard < v->cluster_count; guard++) {
        uint32_t next;
        if (!get_fat(v, last, &next)) return FAT_ERR_IO;
        if (!valid_cluster(v, next)) break;
        last = next;
    }
    uint32_t added = alloc_cluster(v, true);
    if (added == 0) return FAT_ERR_FULL;
    if (!set_fat(v, last, added)) return FAT_ERR_IO;
    return FAT_OK;
}

/* Busca count ranuras libres seguidas; si no hay, agranda la carpeta. */
static int find_free_slots(struct fat_volume *v, uint32_t dir, uint32_t count, uint32_t *first) {
    uint8_t e[32];
    uint32_t run = 0;
    for (uint32_t slot = 0; slot < MAX_DIR_SLOTS; slot++) {
        if (!read_slot(v, dir, slot, e)) {
            int err = extend_dir(v, dir);
            if (err != FAT_OK) return err;
            if (!read_slot(v, dir, slot, e)) return FAT_ERR_IO;
        }
        if (e[0] == 0x00 || e[0] == 0xe5) {
            run++;
            if (run == count) {
                *first = slot + 1 - count;
                return FAT_OK;
            }
        } else {
            run = 0;
        }
    }
    return FAT_ERR_FULL;
}

static void set_entry_cluster(struct fat_volume *v, uint8_t *e, uint32_t cluster) {
    put16(e + 20, v->type == FAT32 ? cluster >> 16 : 0);
    put16(e + 26, cluster & 0xffff);
}

/* Crea las ranuras de una entrada nueva en la carpeta parent. template
 * trae los 32 bytes de la entrada corta (atributos, fechas, clúster, tamaño);
 * aquí se pone el nombre. */
static int link_entry(struct fat_volume *v, const struct fat_entry *parent, const char *name, size_t name_len,
                      uint8_t template[32], struct fat_entry *out) {
    uint16_t u[256];
    int n = name_to_utf16(name, name_len, u);
    if (n < 0) return FAT_ERR_BAD_NAME;
    uint32_t dir = dir_start(v, parent);

    uint8_t name11[11];
    bool need_lfn = !exact_short_name(u, n, name11);
    if (!need_lfn) {
        /* Puede coincidir con el alias corto de otro archivo con nombre largo. */
        bool taken;
        int err = short_exists(v, dir, name11, &taken);
        if (err != FAT_OK) return err;
        need_lfn = taken;
    }
    if (need_lfn) {
        int err = make_alias(v, dir, u, n, name11);
        if (err != FAT_OK) return err;
    }
    uint32_t lfn_count = need_lfn ? (uint32_t)(n + 12) / 13 : 0;
    uint32_t first;
    int err = find_free_slots(v, dir, lfn_count + 1, &first);
    if (err != FAT_OK) return err;

    uint8_t checksum = short_checksum(name11);
    for (uint32_t k = lfn_count; k >= 1; k--) {
        uint8_t e[32];
        memset(e, 0, 32);
        e[0] = (uint8_t)(k | (k == lfn_count ? 0x40 : 0));
        e[11] = ATTR_LFN;
        e[13] = checksum;
        for (int i = 0; i < 13; i++) {
            int idx = (int)(k - 1) * 13 + i;
            uint16_t c = idx < n ? u[idx] : idx == n ? 0x0000 : 0xffff;
            put16(e + lfn_offsets[i], c);
        }
        if (!write_slot(v, dir, first + (lfn_count - k), e)) return FAT_ERR_IO;
    }
    memcpy(template, name11, 11);
    template[12] = 0;
    if (!write_slot(v, dir, first + lfn_count, template)) return FAT_ERR_IO;

    if (out != NULL) {
        size_t i = 0;
        for (; i < name_len && i + 1 < FAT_NAME_MAX; i++) out->name[i] = name[i];
        out->name[i] = '\0';
        out->is_dir = (template[11] & ATTR_DIRECTORY) != 0;
        out->size = out->is_dir ? 0 : le32(template + 28);
        out->first_cluster = (v->type == FAT32 ? (uint32_t)le16(template + 20) << 16 : 0) | le16(template + 26);
        out->has_dirent = true;
        out->dir_cluster = dir;
        out->slot_first = first;
        out->slot_short = first + lfn_count;
    }
    return FAT_OK;
}

static int finish(struct fat_volume *v, int err) {
    if (!fat_flush(v) && err == FAT_OK) {
        err = FAT_ERR_IO;
    }
    return err;
}

/* Clúster que debe ir en ".." para una carpeta dentro de parent. */
static uint32_t dotdot_cluster(struct fat_volume *v, const struct fat_entry *parent) {
    uint32_t c = dir_start(v, parent);
    return (c == root_start_cluster(v)) ? 0 : c;
}

int fat_create(struct fat_volume *v, const char *path, bool is_dir, struct fat_entry *out) {
    struct fat_entry parent, existing;
    const char *name;
    size_t name_len;
    int err = split_parent(v, path, &parent, &name, &name_len);
    if (err != FAT_OK) return err;
    err = find_in(v, &parent, name, name_len, &existing);
    if (err == FAT_OK) return FAT_ERR_EXISTS;
    if (err != FAT_ERR_NOT_FOUND) return err;
    if (!begin_change(v)) return FAT_ERR_IO;

    uint16_t date, time;
    fat_timestamp(&date, &time);
    uint8_t e[32];
    memset(e, 0, 32);
    e[11] = is_dir ? ATTR_DIRECTORY : ATTR_ARCHIVE;
    put16(e + 14, time);
    put16(e + 16, date);
    put16(e + 18, date);
    put16(e + 22, time);
    put16(e + 24, date);

    uint32_t cluster = 0;
    if (is_dir) {
        cluster = alloc_cluster(v, true);
        if (cluster == 0) return finish(v, FAT_ERR_FULL);
        /* Entradas "." y ".." al principio de la carpeta nueva. */
        uint8_t dot[32];
        memcpy(dot, e, 32);
        memcpy(dot, ".          ", 11);
        set_entry_cluster(v, dot, cluster);
        memcpy(v->cluster_buf, dot, 32);
        memcpy(dot, "..         ", 11);
        set_entry_cluster(v, dot, dotdot_cluster(v, &parent));
        memcpy(v->cluster_buf + 32, dot, 32);
        if (!write_cluster(v, cluster, v->cluster_buf)) {
            free_chain(v, cluster);
            return finish(v, FAT_ERR_IO);
        }
        set_entry_cluster(v, e, cluster);
    }
    err = link_entry(v, &parent, name, name_len, e, out);
    if (err != FAT_OK && cluster != 0) {
        free_chain(v, cluster);
    }
    return finish(v, err);
}

/* Guarda tamaño, primer clúster y fecha de modificación en la entrada. */
static int update_dirent(struct fat_volume *v, const struct fat_entry *file) {
    uint8_t e[32];
    if (!file->has_dirent || !read_slot(v, file->dir_cluster, file->slot_short, e)) {
        return FAT_ERR_IO;
    }
    uint16_t date, time;
    fat_timestamp(&date, &time);
    set_entry_cluster(v, e, file->first_cluster);
    put32(e + 28, file->is_dir ? 0 : file->size);
    put16(e + 18, date);
    put16(e + 22, time);
    put16(e + 24, date);
    e[11] |= file->is_dir ? 0 : ATTR_ARCHIVE;
    return write_slot(v, file->dir_cluster, file->slot_short, e) ? FAT_OK : FAT_ERR_IO;
}

/* Escribe datos (o ceros si buf es NULL) sin tocar la entrada de la carpeta. */
static int write_data(struct fat_volume *v, struct fat_entry *file, uint64_t offset, const uint8_t *buf, uint64_t len) {
    if (len == 0) return FAT_OK;
    uint32_t cb = v->cluster_bytes;
    uint32_t cluster = file->first_cluster;
    if (!valid_cluster(v, cluster)) {
        cluster = alloc_cluster(v, false);
        if (cluster == 0) return FAT_ERR_FULL;
        file->first_cluster = cluster;
    }
    for (uint64_t i = 0; i < offset / cb; i++) {
        uint32_t next;
        if (!get_fat(v, cluster, &next)) return FAT_ERR_IO;
        if (!valid_cluster(v, next)) {
            next = alloc_cluster(v, false);
            if (next == 0) return FAT_ERR_FULL;
            if (!set_fat(v, cluster, next)) return FAT_ERR_IO;
        }
        cluster = next;
    }
    uint64_t pos = offset % cb, done = 0;
    for (;;) {
        uint64_t chunk = cb - pos;
        if (chunk > len - done) chunk = len - done;
        if (chunk == cb && buf != NULL) {
            if (!write_cluster(v, cluster, buf + done)) return FAT_ERR_IO;
        } else {
            if (chunk != cb && !read_cluster(v, cluster, v->cluster_buf)) return FAT_ERR_IO;
            if (buf != NULL) {
                memcpy(v->cluster_buf + pos, buf + done, chunk);
            } else {
                memset(v->cluster_buf + pos, 0, chunk);
            }
            if (!write_cluster(v, cluster, v->cluster_buf)) return FAT_ERR_IO;
        }
        done += chunk;
        pos = 0;
        if (offset + done > file->size) {
            file->size = (uint32_t)(offset + done);
        }
        if (done == len) return FAT_OK;
        uint32_t next;
        if (!get_fat(v, cluster, &next)) return FAT_ERR_IO;
        if (!valid_cluster(v, next)) {
            next = alloc_cluster(v, false);
            if (next == 0) return FAT_ERR_FULL;
            if (!set_fat(v, cluster, next)) return FAT_ERR_IO;
        }
        cluster = next;
    }
}

int64_t fat_write(struct fat_volume *v, struct fat_entry *file, uint64_t offset, const void *buf, uint64_t len) {
    if (file->is_dir) return FAT_ERR_IS_DIR;
    if (offset + len > 0xffffffffull) return FAT_ERR_TOO_BIG;
    if (len == 0) return 0;
    if (!begin_change(v)) return FAT_ERR_IO;
    int err = FAT_OK;
    if (offset > file->size) {
        err = write_data(v, file, file->size, NULL, offset - file->size); /* Hueco con ceros. */
    }
    if (err == FAT_OK) {
        err = write_data(v, file, offset, buf, len);
    }
    /* Aunque falte espacio, se guarda lo que sí se escribió. */
    int err2 = update_dirent(v, file);
    err = finish(v, err != FAT_OK ? err : err2);
    return err == FAT_OK ? (int64_t)len : err;
}

int fat_truncate(struct fat_volume *v, struct fat_entry *file, uint32_t size) {
    if (file->is_dir) return FAT_ERR_IS_DIR;
    if (!begin_change(v)) return FAT_ERR_IO;
    int err = FAT_OK;
    if (size > file->size) {
        err = write_data(v, file, file->size, NULL, size - file->size);
    } else if (size < file->size || (size == 0 && file->first_cluster != 0)) {
        uint32_t keep = (size + v->cluster_bytes - 1) / v->cluster_bytes;
        if (keep == 0) {
            free_chain(v, file->first_cluster);
            file->first_cluster = 0;
        } else {
            uint32_t cluster = file->first_cluster;
            for (uint32_t i = 1; i < keep && cluster != 0; i++) {
                cluster = next_cluster(v, cluster);
            }
            uint32_t rest;
            if (cluster == 0 || !get_fat(v, cluster, &rest) || !set_fat(v, cluster, end_of_chain(v))) {
                err = FAT_ERR_IO;
            } else {
                free_chain(v, rest);
            }
        }
        file->size = size;
    }
    int err2 = update_dirent(v, file);
    return finish(v, err != FAT_OK ? err : err2);
}

static bool nonempty_visit(const struct fat_entry *e, void *ctx) {
    (void)e;
    *(bool *)ctx = true;
    return false;
}

static int unlink_slots(struct fat_volume *v, const struct fat_entry *entry) {
    uint8_t e[32];
    for (uint32_t s = entry->slot_first; s <= entry->slot_short; s++) {
        if (!read_slot(v, entry->dir_cluster, s, e)) return FAT_ERR_IO;
        e[0] = 0xe5;
        if (!write_slot(v, entry->dir_cluster, s, e)) return FAT_ERR_IO;
    }
    return FAT_OK;
}

int fat_remove(struct fat_volume *v, const char *path) {
    struct fat_entry entry;
    int err = lookup(v, path, &entry);
    if (err != FAT_OK) return err;
    if (!entry.has_dirent) return FAT_ERR_BAD_NAME; /* La raíz. */
    if (entry.is_dir) {
        bool nonempty = false;
        if (!fat_list(v, &entry, nonempty_visit, &nonempty)) return FAT_ERR_IO;
        if (nonempty) return FAT_ERR_NOT_EMPTY;
    }
    if (!begin_change(v)) return FAT_ERR_IO;
    err = unlink_slots(v, &entry);
    if (err == FAT_OK) {
        free_chain(v, entry.first_cluster);
    }
    return finish(v, err);
}

int fat_rename(struct fat_volume *v, const char *from, const char *to) {
    struct fat_entry src, parent, existing;
    int err = lookup(v, from, &src);
    if (err != FAT_OK) return err;
    if (!src.has_dirent) return FAT_ERR_BAD_NAME;
    const char *name;
    size_t name_len;
    err = split_parent(v, to, &parent, &name, &name_len);
    if (err != FAT_OK) return err;
    err = find_in(v, &parent, name, name_len, &existing);
    if (err == FAT_OK) {
        /* Solo se permite si es la misma entrada (cambiar mayúsculas). */
        if (existing.dir_cluster != src.dir_cluster || existing.slot_short != src.slot_short) {
            return FAT_ERR_EXISTS;
        }
    } else if (err != FAT_ERR_NOT_FOUND) {
        return err;
    }
    uint32_t new_dir = dir_start(v, &parent);
    if (src.is_dir) {
        /* Una carpeta no puede moverse dentro de sí misma: subir desde el destino por "..". */
        uint32_t c = new_dir;
        for (uint32_t guard = 0; c != 0 && c != root_start_cluster(v) && guard < 4096; guard++) {
            if (c == src.first_cluster) return FAT_ERR_BAD_NAME;
            uint8_t e[32];
            if (!read_slot(v, c, 1, e)) return FAT_ERR_IO;
            c = (v->type == FAT32 ? (uint32_t)le16(e + 20) << 16 : 0) | le16(e + 26);
        }
    }
    if (!begin_change(v)) return FAT_ERR_IO;

    uint8_t e[32];
    if (!read_slot(v, src.dir_cluster, src.slot_short, e)) return finish(v, FAT_ERR_IO);
    /* Primero se crea la entrada nueva y luego se borra la vieja: si se corta
     * la luz en medio, el archivo aparece dos veces en lugar de perderse. */
    struct fat_entry moved;
    err = link_entry(v, &parent, name, name_len, e, &moved);
    if (err == FAT_OK) {
        err = unlink_slots(v, &src);
    }
    if (err == FAT_OK && src.is_dir && new_dir != src.dir_cluster) {
        uint8_t dd[32];
        if (!read_slot(v, src.first_cluster, 1, dd)) {
            err = FAT_ERR_IO;
        } else {
            set_entry_cluster(v, dd, dotdot_cluster(v, &parent));
            if (!write_slot(v, src.first_cluster, 1, dd)) err = FAT_ERR_IO;
        }
    }
    return finish(v, err);
}
