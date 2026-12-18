/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "block.h"
#include "console.h"
#include "heap.h"

int memcmp(const void *a, const void *b, size_t n);

static struct block_device *devices[BLOCK_MAX_DEVICES];
static int count;

static void set_name(char *dst, size_t cap, const char *base, int number) {
    size_t i = 0;
    for (; base[i] != '\0' && i + 4 < cap; i++) {
        dst[i] = base[i];
    }
    if (number >= 10) {
        dst[i++] = (char)('0' + number / 10);
    }
    dst[i++] = (char)('0' + number % 10);
    dst[i] = '\0';
}

static void copy_str(char *dst, size_t cap, const char *src) {
    size_t i = 0;
    for (; src[i] != '\0' && i + 1 < cap; i++) {
        dst[i] = src[i];
    }
    dst[i] = '\0';
}

bool block_read(struct block_device *dev, uint64_t lba, uint32_t n, void *buf) {
    if (lba + n > dev->sector_count) {
        return false;
    }
    if (dev->parent != NULL) {
        return block_read(dev->parent, dev->first_lba + lba, n, buf);
    }
    return dev->ops->read(dev, lba, n, buf);
}

bool block_write(struct block_device *dev, uint64_t lba, uint32_t n, const void *buf) {
    if (lba + n > dev->sector_count) {
        return false;
    }
    if (dev->parent != NULL) {
        return block_write(dev->parent, dev->first_lba + lba, n, buf);
    }
    return dev->ops->write != NULL && dev->ops->write(dev, lba, n, buf);
}

static void add(struct block_device *dev) {
    if (count < BLOCK_MAX_DEVICES) {
        devices[count++] = dev;
    }
}

static void add_partition(struct block_device *disk, int number, uint64_t first, uint64_t sectors,
                          const char *type) {
    if (sectors == 0 || first + sectors > disk->sector_count) {
        return;
    }
    struct block_device *p = kzalloc(sizeof(*p));
    if (p == NULL) {
        return;
    }
    char base[16];
    copy_str(base, sizeof(base), disk->name);
    size_t len = 0;
    while (base[len] != '\0') len++;
    base[len++] = 'p';
    base[len] = '\0';
    set_name(p->name, sizeof(p->name), base, number);
    p->sector_size = disk->sector_size;
    p->sector_count = sectors;
    p->parent = disk;
    p->first_lba = first;
    copy_str(p->partition_type, sizeof(p->partition_type), type);
    add(p);
}

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t le64(const uint8_t *p) {
    return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32);
}

/* GUID de "datos básicos de Microsoft" (FAT y NTFS) y de la partición de sistema EFI. */
static const uint8_t guid_basic_data[16] = {
    0xa2, 0xa0, 0xd0, 0xeb, 0xe5, 0xb9, 0x33, 0x44, 0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7 };
static const uint8_t guid_efi_system[16] = {
    0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11, 0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b };

static void scan_gpt(struct block_device *disk, uint8_t *sector) {
    if (!block_read(disk, 1, 1, sector) || memcmp(sector, "EFI PART", 8) != 0) {
        return;
    }
    uint64_t entries_lba = le64(sector + 72);
    uint32_t entry_count = le32(sector + 80);
    uint32_t entry_size = le32(sector + 84);
    if (entry_size < 128 || entry_size > 512 || entry_count > 256) {
        return;
    }
    int number = 1;
    uint32_t per_sector = 512 / entry_size;
    for (uint32_t i = 0; i < entry_count; i += per_sector) {
        if (!block_read(disk, entries_lba + i / per_sector, 1, sector)) {
            return;
        }
        for (uint32_t j = 0; j < per_sector && i + j < entry_count; j++) {
            const uint8_t *e = sector + j * entry_size;
            static const uint8_t zero[16];
            if (memcmp(e, zero, 16) == 0) {
                continue;
            }
            uint64_t first = le64(e + 32), last = le64(e + 40);
            const char *type = memcmp(e, guid_basic_data, 16) == 0 ? "datos (FAT o NTFS)"
                             : memcmp(e, guid_efi_system, 16) == 0 ? "sistema EFI"
                             : "otra (GPT)";
            add_partition(disk, number++, first, last >= first ? last - first + 1 : 0, type);
        }
    }
}

static const char *mbr_type_name(uint8_t type) {
    switch (type) {
    case 0x01: case 0x04: case 0x06: case 0x0e: return "FAT12/16";
    case 0x0b: case 0x0c: return "FAT32";
    case 0x07: return "NTFS o exFAT";
    case 0xef: return "sistema EFI";
    case 0x83: return "Linux";
    default:   return "otra (MBR)";
    }
}

static void scan_partitions(struct block_device *disk) {
    uint8_t *sector = kmalloc(512);
    if (sector == NULL || disk->sector_size != 512 || !block_read(disk, 0, 1, sector)) {
        kfree(sector);
        return;
    }
    if (sector[510] == 0x55 && sector[511] == 0xaa) {
        /* Tabla MBR, o MBR protector de un disco GPT. */
        bool gpt = false;
        int number = 1;
        for (int i = 0; i < 4; i++) {
            const uint8_t *e = sector + 446 + i * 16;
            if (e[4] == 0xee) {
                gpt = true;
                break;
            }
        }
        if (gpt) {
            scan_gpt(disk, sector);
        } else {
            uint8_t entries[64];
            for (int i = 0; i < 64; i++) entries[i] = sector[446 + i];
            /* Un sector de arranque FAT sin tabla de particiones ("superdisquete")
             * también termina en 55 AA; se distingue por sus campos. */
            bool looks_like_fat = (sector[0] == 0xeb || sector[0] == 0xe9)
                               && (sector[11] | (sector[12] << 8)) == 512;
            for (int i = 0; i < 4 && !looks_like_fat; i++) {
                const uint8_t *e = entries + i * 16;
                if (e[4] != 0) {
                    add_partition(disk, number++, le32(e + 8), le32(e + 12), mbr_type_name(e[4]));
                }
            }
        }
    }
    kfree(sector);
}

void block_register_disk(struct block_device *disk) {
    int disks = 0;
    for (int i = 0; i < count; i++) {
        if (devices[i]->parent == NULL) disks++;
    }
    set_name(disk->name, sizeof(disk->name), "disco", disks);
    add(disk);
    scan_partitions(disk);
}

int block_count(void) {
    return count;
}

struct block_device *block_get(int index) {
    return index >= 0 && index < count ? devices[index] : NULL;
}
