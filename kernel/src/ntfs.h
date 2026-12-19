/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Lectura de NTFS, el sistema de archivos de Windows. Solo lectura: escribir
 * en NTFS sin dañarlo (registro $LogFile, seguridad...) es mucho más delicado. */
#ifndef MONE_NTFS_H
#define MONE_NTFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct block_device;
struct ntfs_volume;

#define NTFS_NAME_MAX 256

struct ntfs_entry {
    char name[NTFS_NAME_MAX]; /* UTF-8. */
    bool is_dir;
    uint64_t size;
    uint64_t mft;             /* Número de registro en la tabla maestra ($MFT). */
};

/* Devuelve NULL si el dispositivo no tiene NTFS. */
struct ntfs_volume *ntfs_mount(struct block_device *dev);

const char *ntfs_label(struct ntfs_volume *vol);
uint64_t ntfs_total_bytes(struct ntfs_volume *vol);

/* Busca una ruta, sin distinguir mayúsculas. */
bool ntfs_lookup(struct ntfs_volume *vol, const char *path, struct ntfs_entry *out);

/* Llama a visit por cada entrada de la carpeta; se detiene si devuelve false. */
bool ntfs_list(struct ntfs_volume *vol, const struct ntfs_entry *dir,
               bool (*visit)(const struct ntfs_entry *entry, void *ctx), void *ctx);

/* Lee desde offset. Devuelve los bytes leídos o -1 (también si el archivo
 * está comprimido o cifrado, que de momento no se leen). */
int64_t ntfs_read(struct ntfs_volume *vol, const struct ntfs_entry *file, uint64_t offset,
                  void *buf, uint64_t len);

#endif
