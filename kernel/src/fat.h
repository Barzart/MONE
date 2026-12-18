/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Sistema de archivos FAT (12, 16 y 32) con nombres largos. De momento solo lectura. */
#ifndef MONE_FAT_H
#define MONE_FAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct block_device;
struct fat_volume;

#define FAT_NAME_MAX 256

struct fat_entry {
    char name[FAT_NAME_MAX]; /* UTF-8. */
    bool is_dir;
    uint32_t size;
    uint32_t first_cluster;
};

/* Devuelve NULL si el dispositivo no tiene un sistema FAT válido. */
struct fat_volume *fat_mount(struct block_device *dev);

/* Nombre de la etiqueta del volumen y tipo ("FAT32"...). */
const char *fat_label(struct fat_volume *vol);
const char *fat_type_name(struct fat_volume *vol);
uint64_t fat_total_bytes(struct fat_volume *vol);

/* Busca una ruta ("/programas/hola.elf"); sin distinguir mayúsculas. */
bool fat_lookup(struct fat_volume *vol, const char *path, struct fat_entry *out);

/* Llama a visit por cada entrada del directorio; si visit devuelve false, se detiene. */
bool fat_list(struct fat_volume *vol, const struct fat_entry *dir,
              bool (*visit)(const struct fat_entry *entry, void *ctx), void *ctx);

/* Lee hasta len bytes desde offset. Devuelve los bytes leídos o -1 si hay error. */
int64_t fat_read(struct fat_volume *vol, const struct fat_entry *file, uint64_t offset,
                 void *buf, uint64_t len);

#endif
