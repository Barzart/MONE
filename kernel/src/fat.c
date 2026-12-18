/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "block.h"
#include "console.h"
#include "fat.h"
#include "heap.h"

void *memcpy(void *dest, const void *src, size_t n);
int memcmp(const void *a, const void *b, size_t n);

enum fat_type { FAT12, FAT16, FAT32 };

struct fat_volume {
    struct block_device *dev;
    enum fat_type type;
    uint32_t bytes_per_sector;
    uint32_t sectors_per_cluster;
    uint32_t cluster_bytes;
    uint32_t fat_start;          /* Primer sector de la tabla FAT. */
    uint32_t fat_sectors;
    uint32_t root_start;         /* FAT12/16: sector del directorio raíz. */
    uint32_t root_sectors;
    uint32_t root_cluster;       /* FAT32: primer clúster de la raíz. */
    uint32_t data_start;
    uint32_t cluster_count;
    uint64_t total_sectors;
    char label[12];
    /* Caché de un sector de la tabla FAT. */
    uint32_t cached_fat_sector;
    uint8_t *fat_cache;
    uint8_t *cluster_buf;
};

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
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
    }

    const uint8_t *label = v->type == FAT32 ? bs + 71 : bs + 43;
    memcpy(v->label, label, 11);
    v->label[11] = '\0';
    for (int i = 10; i >= 0 && v->label[i] == ' '; i--) {
        v->label[i] = '\0';
    }

    v->fat_cache = kmalloc(512);
    v->cluster_buf = kmalloc(v->cluster_bytes);
    v->cached_fat_sector = 0xffffffff;
    kfree(bs);
    if (v->fat_cache == NULL || v->cluster_buf == NULL) {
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

static bool read_fat_byte(struct fat_volume *v, uint32_t offset, uint8_t *out) {
    uint32_t sector = v->fat_start + offset / 512;
    if (sector != v->cached_fat_sector) {
        if (!block_read(v->dev, sector, 1, v->fat_cache)) {
            return false;
        }
        v->cached_fat_sector = sector;
    }
    *out = v->fat_cache[offset % 512];
    return true;
}

/* Siguiente clúster de la cadena; 0 si es el final o hay un error. */
static uint32_t next_cluster(struct fat_volume *v, uint32_t cluster) {
    uint32_t value = 0;
    uint8_t b[4];
    switch (v->type) {
    case FAT12: {
        uint32_t off = cluster + cluster / 2;
        if (!read_fat_byte(v, off, &b[0]) || !read_fat_byte(v, off + 1, &b[1])) return 0;
        value = (uint32_t)(b[0] | (b[1] << 8));
        value = (cluster & 1) ? value >> 4 : value & 0xfff;
        if (value >= 0xff8) return 0;
        break;
    }
    case FAT16:
        for (int i = 0; i < 2; i++) if (!read_fat_byte(v, cluster * 2 + i, &b[i])) return 0;
        value = (uint32_t)(b[0] | (b[1] << 8));
        if (value >= 0xfff8) return 0;
        break;
    case FAT32:
        for (int i = 0; i < 4; i++) if (!read_fat_byte(v, cluster * 4 + i, &b[i])) return 0;
        value = le32(b) & 0x0fffffff;
        if (value >= 0x0ffffff8) return 0;
        break;
    }
    if (value < 2 || value >= v->cluster_count + 2) {
        return 0; /* Libre, defectuoso o fuera de rango. */
    }
    return value;
}

static bool read_cluster(struct fat_volume *v, uint32_t cluster, void *buf) {
    uint64_t lba = v->data_start + (uint64_t)(cluster - 2) * v->sectors_per_cluster;
    return block_read(v->dev, lba, v->sectors_per_cluster, buf);
}

/* --- Nombres --- */

static void put_utf8(char *out, size_t *pos, uint32_t cp) {
    if (*pos + 4 >= FAT_NAME_MAX) return;
    if (cp < 0x80) {
        out[(*pos)++] = (char)cp;
    } else if (cp < 0x800) {
        out[(*pos)++] = (char)(0xc0 | (cp >> 6));
        out[(*pos)++] = (char)(0x80 | (cp & 0x3f));
    } else {
        out[(*pos)++] = (char)(0xe0 | (cp >> 12));
        out[(*pos)++] = (char)(0x80 | ((cp >> 6) & 0x3f));
        out[(*pos)++] = (char)(0x80 | (cp & 0x3f));
    }
}

static void short_name(const uint8_t *e, char *out) {
    size_t pos = 0;
    bool lower_name = e[12] & 0x08, lower_ext = e[12] & 0x10;
    for (int i = 0; i < 8 && e[i] != ' '; i++) {
        char c = (char)(i == 0 && e[0] == 0x05 ? 0xe5 : e[i]);
        out[pos++] = (lower_name && c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    if (e[8] != ' ') {
        out[pos++] = '.';
        for (int i = 8; i < 11 && e[i] != ' '; i++) {
            char c = (char)e[i];
            out[pos++] = (lower_ext && c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
        }
    }
    out[pos] = '\0';
}

/* Recorre las entradas de un directorio, juntando los nombres largos. */
struct dir_walk {
    uint16_t lfn[260];
    bool lfn_valid;
};

static bool handle_entry(struct dir_walk *w, const uint8_t *e,
                         bool (*visit)(const struct fat_entry *, void *), void *ctx, bool *stop) {
    if (e[0] == 0x00) {
        *stop = true;
        return true;
    }
    if (e[0] == 0xe5) {
        w->lfn_valid = false;
        return true;
    }
    if (e[11] == 0x0f) { /* Trozo de nombre largo. */
        int seq = e[0] & 0x1f;
        if (seq < 1 || seq > 20) {
            w->lfn_valid = false;
            return true;
        }
        if (e[0] & 0x40) {
            for (int i = 0; i < 260; i++) w->lfn[i] = 0;
            w->lfn_valid = true;
        }
        static const int offsets[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
        for (int i = 0; i < 13; i++) {
            w->lfn[(seq - 1) * 13 + i] = le16(e + offsets[i]);
        }
        return true;
    }
    if (e[11] & 0x08) { /* Etiqueta del volumen. */
        w->lfn_valid = false;
        return true;
    }

    struct fat_entry entry;
    if (w->lfn_valid) {
        size_t pos = 0;
        for (int i = 0; i < 260 && w->lfn[i] != 0 && w->lfn[i] != 0xffff; i++) {
            put_utf8(entry.name, &pos, w->lfn[i]);
        }
        entry.name[pos] = '\0';
    } else {
        short_name(e, entry.name);
    }
    w->lfn_valid = false;
    entry.is_dir = (e[11] & 0x10) != 0;
    entry.size = le32(e + 28);
    entry.first_cluster = ((uint32_t)le16(e + 20) << 16) | le16(e + 26);
    if (entry.name[0] == '.' && (entry.name[1] == '\0' || (entry.name[1] == '.' && entry.name[2] == '\0'))) {
        return true; /* Omitir "." y "..". */
    }
    if (!visit(&entry, ctx)) {
        *stop = true;
    }
    return true;
}

bool fat_list(struct fat_volume *v, const struct fat_entry *dir,
              bool (*visit)(const struct fat_entry *, void *), void *ctx) {
    struct dir_walk *w = kzalloc(sizeof(*w));
    if (w == NULL) return false;
    bool stop = false, ok = true;
    uint32_t cluster = dir != NULL ? dir->first_cluster : (v->type == FAT32 ? v->root_cluster : 0);

    if (cluster == 0) {
        /* Raíz fija de FAT12/16. */
        for (uint32_t s = 0; s < v->root_sectors && !stop && ok; s++) {
            ok = block_read(v->dev, v->root_start + s, 1, v->cluster_buf);
            for (uint32_t i = 0; ok && i < 512 && !stop; i += 32) {
                handle_entry(w, v->cluster_buf + i, visit, ctx, &stop);
            }
        }
    } else {
        for (uint32_t guard = 0; cluster != 0 && !stop && ok && guard < v->cluster_count; guard++) {
            ok = read_cluster(v, cluster, v->cluster_buf);
            for (uint32_t i = 0; ok && i < v->cluster_bytes && !stop; i += 32) {
                handle_entry(w, v->cluster_buf + i, visit, ctx, &stop);
            }
            cluster = next_cluster(v, cluster);
        }
    }
    kfree(w);
    return ok;
}

/* Comparación sin distinguir mayúsculas (ASCII y las letras acentuadas más comunes). */
static uint32_t fold(uint32_t c) {
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c >= 0xc0 && c <= 0xde && c != 0xd7) return c + 32; /* À-Þ → à-þ */
    return c;
}

static uint32_t next_cp(const char **s) {
    const uint8_t *p = (const uint8_t *)*s;
    uint32_t c = p[0];
    int extra = 0;
    if (c >= 0xf0) { c &= 0x07; extra = 3; }
    else if (c >= 0xe0) { c &= 0x0f; extra = 2; }
    else if (c >= 0xc0) { c &= 0x1f; extra = 1; }
    p++;
    for (int i = 0; i < extra && (*p & 0xc0) == 0x80; i++) {
        c = (c << 6) | (*p++ & 0x3f);
    }
    *s = (const char *)p;
    return c;
}

static bool name_eq(const char *a, const char *b, size_t blen) {
    const char *bend = b + blen;
    while (*a != '\0' && b < bend) {
        if (fold(next_cp(&a)) != fold(next_cp(&b))) return false;
    }
    return *a == '\0' && b == bend;
}

struct find_ctx {
    const char *want;
    size_t want_len;
    struct fat_entry *out;
    bool found;
};

static bool find_visit(const struct fat_entry *e, void *ctx) {
    struct find_ctx *f = ctx;
    if (name_eq(e->name, f->want, f->want_len)) {
        *f->out = *e;
        f->found = true;
        return false;
    }
    return true;
}

bool fat_lookup(struct fat_volume *v, const char *path, struct fat_entry *out) {
    struct fat_entry current = { .name = "/", .is_dir = true, .size = 0,
                                 .first_cluster = v->type == FAT32 ? v->root_cluster : 0 };
    while (*path == '/') path++;
    while (*path != '\0') {
        if (!current.is_dir) return false;
        const char *end = path;
        while (*end != '\0' && *end != '/') end++;
        struct fat_entry next;
        struct find_ctx f = { path, (size_t)(end - path), &next, false };
        bool is_root = current.first_cluster == 0 || (v->type == FAT32 && current.first_cluster == v->root_cluster);
        if (!fat_list(v, is_root ? NULL : &current, find_visit, &f) || !f.found) {
            return false;
        }
        current = next;
        path = end;
        while (*path == '/') path++;
    }
    *out = current;
    return true;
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
    while (done < len && cluster != 0) {
        if (!read_cluster(v, cluster, v->cluster_buf)) return -1;
        uint64_t chunk = v->cluster_bytes - pos;
        if (chunk > len - done) chunk = len - done;
        memcpy(out + done, v->cluster_buf + pos, chunk);
        done += chunk;
        pos = 0;
        cluster = next_cluster(v, cluster);
    }
    return done == len ? (int64_t)done : -1;
}
