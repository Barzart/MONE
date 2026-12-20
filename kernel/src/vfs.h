/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Sistema de archivos virtual: una sola vista de árbol para todos los volúmenes.
 *
 * El primer volumen FAT (o, si no hay, el primer NTFS) se monta en "/". Los
 * demás aparecen en "/discos/<nombre>", por ejemplo "/discos/disco1p2".
 * Las rutas son absolutas y no distinguen mayúsculas. Los errores son los
 * FAT_ERR_* de fat.h (números negativos). */
#ifndef MONE_VFS_H
#define MONE_VFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "fat.h"

struct block_device;

#define VFS_NAME_MAX 256
#define VFS_MOUNTS_DIR "discos"

struct vfs_entry {
    char name[VFS_NAME_MAX]; /* UTF-8. */
    bool is_dir;
    uint64_t size;
};

/* Busca sistemas de archivos en los discos y los monta. Devuelve cuántos. */
int vfs_init(void);

/* Volúmenes montados: dispositivo, ruta ("/" o "/discos/...") y descripción
 * ("FAT32 'MONE' en disco0p1"). */
int vfs_mount_count(void);
struct block_device *vfs_mount_device(int index);
const char *vfs_mount_path(int index);
const char *vfs_mount_description(int index);
/* Dónde está montado un dispositivo, o NULL. */
const char *vfs_mount_point(struct block_device *dev);

bool vfs_stat(const char *path, struct vfs_entry *out);
bool vfs_list(const char *path, bool (*visit)(const struct vfs_entry *entry, void *ctx), void *ctx);

/* Lee un archivo entero en memoria nueva (liberar con kfree). */
bool vfs_read_all(const char *path, void **data, size_t *size);

int vfs_write_all(const char *path, const void *data, size_t size, bool append);
int vfs_mkdir(const char *path);
int vfs_remove(const char *path);
int vfs_rename(const char *from, const char *to);
const char *vfs_error_text(int err);

/* Espacio del volumen que contiene path (libre: -1 si no se sabe). */
bool vfs_space(const char *path, uint64_t *total, int64_t *free);

/* Archivos abiertos. */
#define VFS_READ     0x01
#define VFS_WRITE    0x02
#define VFS_CREATE   0x04  /* Crear si no existe. */
#define VFS_TRUNCATE 0x08  /* Vaciar al abrir. */
#define VFS_APPEND   0x10  /* Cada escritura va al final. */

struct vfs_file;

/* Devuelve NULL y pone el error en *err (si no es NULL). */
struct vfs_file *vfs_open(const char *path, int flags, int *err);
int64_t vfs_read(struct vfs_file *f, void *buf, uint64_t len);
int64_t vfs_write(struct vfs_file *f, const void *buf, uint64_t len);
int64_t vfs_seek(struct vfs_file *f, int64_t offset, int whence); /* 0 inicio, 1 actual, 2 final */
/* Cambia el tamaño del archivo (recorta o alarga con ceros). 0 o un error. */
int vfs_truncate(struct vfs_file *f, uint64_t size);
uint64_t vfs_size(struct vfs_file *f);
void vfs_close(struct vfs_file *f);

/* ¿La ruta está dentro de /sistema? Esa carpeta (las DLL, cmd.exe, la
 * letra) es de solo lectura para todos mientras MONE funciona: así ningún
 * programa puede reemplazar una pieza del sistema por otra con trampa. */
bool vfs_is_system_path(const char *path);

/* ¿Puede quien llama (users_current) leer o cambiar esa ruta? FAT_OK, o
 * FAT_ERR_PROTECTED / FAT_ERR_DENIED. Las funciones de vfs ya lo revisan. */
int vfs_access(const char *path, bool write);

/* Ruta tal como la entiende el disco ("/A/./b/../C." -> "/a/c"). Devuelve
 * cuántos trozos tiene, o -1 si no cabe. */
#define VFS_PATH_MAX 512
int vfs_normalize(const char *path, char *out, size_t size);

#endif
