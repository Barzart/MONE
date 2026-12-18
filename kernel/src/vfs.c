/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "block.h"
#include "console.h"
#include "fat.h"
#include "heap.h"
#include "sched.h"
#include "vfs.h"

#define MAX_FILE_SIZE (64u * 1024 * 1024)

static struct fat_volume *root;
static struct block_device *root_dev;
static char description[64];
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

bool vfs_init(void) {
    /* Primero las particiones, luego los discos enteros (sin tabla de particiones). */
    for (int pass = 0; pass < 2 && root == NULL; pass++) {
        for (int i = 0; i < block_count(); i++) {
            struct block_device *dev = block_get(i);
            if ((pass == 0) != (dev->parent != NULL)) {
                continue;
            }
            struct fat_volume *vol = fat_mount(dev);
            if (vol != NULL) {
                root = vol;
                root_dev = dev;
                break;
            }
        }
    }
    return root != NULL;
}

struct block_device *vfs_root_device(void) {
    return root_dev;
}

const char *vfs_root_description(void) {
    if (root == NULL) {
        return "ninguno";
    }
    /* "FAT32 'MONE' en disco0p1" */
    size_t pos = 0;
    const char *parts[] = { fat_type_name(root), " '", fat_label(root), "' en ", root_dev->name };
    for (size_t p = 0; p < sizeof(parts) / sizeof(parts[0]); p++) {
        for (const char *c = parts[p]; *c != '\0' && pos + 1 < sizeof(description); c++) {
            description[pos++] = *c;
        }
    }
    description[pos] = '\0';
    return description;
}

bool vfs_stat(const char *path, struct fat_entry *out) {
    if (root == NULL) return false;
    lock();
    bool ok = fat_lookup(root, path, out);
    unlock();
    return ok;
}

bool vfs_list(const char *path, bool (*visit)(const struct fat_entry *, void *), void *ctx) {
    if (root == NULL) return false;
    lock();
    struct fat_entry dir;
    bool ok = fat_lookup(root, path, &dir) && dir.is_dir;
    if (ok) {
        bool is_root = true;
        for (const char *p = path; *p != '\0'; p++) {
            if (*p != '/') is_root = false;
        }
        ok = fat_list(root, is_root ? NULL : &dir, visit, ctx);
    }
    unlock();
    return ok;
}

bool vfs_read_all(const char *path, void **data, size_t *size) {
    if (root == NULL) return false;
    lock();
    struct fat_entry file;
    bool ok = fat_lookup(root, path, &file) && !file.is_dir && file.size <= MAX_FILE_SIZE;
    void *buf = NULL;
    if (ok) {
        buf = kmalloc(file.size > 0 ? file.size : 1);
        ok = buf != NULL && fat_read(root, &file, 0, buf, file.size) == (int64_t)file.size;
    }
    unlock();
    if (!ok) {
        kfree(buf);
        return false;
    }
    *data = buf;
    *size = file.size;
    return true;
}
