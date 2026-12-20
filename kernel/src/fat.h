/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Sistema de archivos FAT (12, 16 y 32) con nombres largos: lectura y escritura. */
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
    uint32_t first_cluster;  /* 0: archivo vacío (o la raíz). */
    /* Dónde está la entrada dentro de su carpeta (para modificarla). */
    bool has_dirent;         /* false solo para la raíz. */
    uint32_t dir_cluster;    /* Carpeta que la contiene; 0 = raíz fija de FAT12/16. */
    uint32_t slot_first;     /* Primera ranura de 32 bytes (nombre largo incluido). */
    uint32_t slot_short;     /* Ranura con el nombre corto y los datos. */
};

/* Devuelve NULL si el dispositivo no tiene un sistema FAT válido. */
struct fat_volume *fat_mount(struct block_device *dev);

/* Nombre de la etiqueta del volumen y tipo ("FAT32"...). */
const char *fat_label(struct fat_volume *vol);
const char *fat_type_name(struct fat_volume *vol);
uint64_t fat_total_bytes(struct fat_volume *vol);
/* Espacio libre en bytes (recorre la tabla FAT). */
uint64_t fat_free_bytes(struct fat_volume *vol);

/* Busca una ruta ("/programas/hola.elf"); sin distinguir mayúsculas. */
bool fat_lookup(struct fat_volume *vol, const char *path, struct fat_entry *out);

/* Llama a visit por cada entrada del directorio (NULL = raíz); si visit
 * devuelve false, se detiene. */
bool fat_list(struct fat_volume *vol, const struct fat_entry *dir,
              bool (*visit)(const struct fat_entry *entry, void *ctx), void *ctx);

/* Lee hasta len bytes desde offset. Devuelve los bytes leídos o -1 si hay error. */
int64_t fat_read(struct fat_volume *vol, const struct fat_entry *file, uint64_t offset,
                 void *buf, uint64_t len);

/* --- Escritura --- */

enum fat_error {
    FAT_OK = 0,
    FAT_ERR_IO = -1,
    FAT_ERR_NOT_FOUND = -2,
    FAT_ERR_EXISTS = -3,
    FAT_ERR_NOT_DIR = -4,
    FAT_ERR_IS_DIR = -5,
    FAT_ERR_NOT_EMPTY = -6,
    FAT_ERR_FULL = -7,
    FAT_ERR_BAD_NAME = -8,
    FAT_ERR_TOO_BIG = -9,
    FAT_ERR_INVALID = -10,
    FAT_ERR_READ_ONLY = -11,
    FAT_ERR_PROTECTED = -12, /* Carpeta del sistema: nadie la cambia mientras MONE funciona. */
    FAT_ERR_DENIED = -13,    /* Es de otro usuario o solo para administradores. */
};

const char *fat_error_text(int err);

/* Crea un archivo vacío o una carpeta. */
int fat_create(struct fat_volume *vol, const char *path, bool is_dir, struct fat_entry *out);

/* Escribe len bytes en offset, haciendo crecer el archivo si hace falta.
 * Actualiza file (tamaño y primer clúster). Devuelve los bytes escritos o un error. */
int64_t fat_write(struct fat_volume *vol, struct fat_entry *file, uint64_t offset,
                  const void *buf, uint64_t len);

/* Recorta (o alarga con ceros) el archivo a size bytes. */
int fat_truncate(struct fat_volume *vol, struct fat_entry *file, uint32_t size);

/* Borra un archivo o una carpeta vacía. */
int fat_remove(struct fat_volume *vol, const char *path);

/* Cambia el nombre o mueve un archivo o carpeta dentro del volumen. */
int fat_rename(struct fat_volume *vol, const char *from, const char *to);

#endif
