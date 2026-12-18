/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Sistema de archivos virtual: una sola vista de árbol para todos los volúmenes.
 * De momento se monta el primer volumen FAT encontrado en "/". */
#ifndef MONE_VFS_H
#define MONE_VFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "fat.h"

struct block_device;

/* Busca un sistema de archivos en los discos y lo monta en "/". */
bool vfs_init(void);

/* Dispositivo montado en "/" (NULL si no hay ninguno). */
struct block_device *vfs_root_device(void);
const char *vfs_root_description(void);

bool vfs_stat(const char *path, struct fat_entry *out);
bool vfs_list(const char *path, bool (*visit)(const struct fat_entry *entry, void *ctx), void *ctx);

/* Lee un archivo entero en memoria nueva (liberar con kfree). */
bool vfs_read_all(const char *path, void **data, size_t *size);

#endif
