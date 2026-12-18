/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Dispositivos de bloques: discos y particiones, leídos por sectores. */
#ifndef MONE_BLOCK_H
#define MONE_BLOCK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct block_device;

struct block_ops {
    /* Devuelven true si la operación terminó bien. */
    bool (*read)(struct block_device *dev, uint64_t lba, uint32_t count, void *buf);
    bool (*write)(struct block_device *dev, uint64_t lba, uint32_t count, const void *buf);
};

struct block_device {
    char name[16];          /* "disco0", "disco0p1"... */
    char model[41];         /* Modelo que informa el disco (vacío en particiones). */
    uint32_t sector_size;
    uint64_t sector_count;
    const struct block_ops *ops;
    void *driver_data;
    /* Solo en particiones: */
    struct block_device *parent;
    uint64_t first_lba;
    char partition_type[24];
};

#define BLOCK_MAX_DEVICES 32

/* Registra un disco y busca sus particiones (MBR o GPT). */
void block_register_disk(struct block_device *disk);

bool block_read(struct block_device *dev, uint64_t lba, uint32_t count, void *buf);
bool block_write(struct block_device *dev, uint64_t lba, uint32_t count, const void *buf);

int block_count(void);
struct block_device *block_get(int index);

#endif
