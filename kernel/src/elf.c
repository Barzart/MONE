/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "console.h"
#include "elf.h"
#include "pmm.h"
#include "vmm.h"

void *memcpy(void *dest, const void *src, size_t n);

#define USER_LIMIT 0x0000800000000000ULL
#define PT_LOAD 1
#define PF_X 1
#define PF_W 2

struct elf64_header {
    uint8_t ident[16];
    uint16_t type;
    uint16_t machine;
    uint32_t version;
    uint64_t entry;
    uint64_t phoff;
    uint64_t shoff;
    uint32_t flags;
    uint16_t ehsize;
    uint16_t phentsize;
    uint16_t phnum;
    uint16_t shentsize;
    uint16_t shnum;
    uint16_t shstrndx;
} __attribute__((packed));

struct elf64_phdr {
    uint32_t type;
    uint32_t flags;
    uint64_t offset;
    uint64_t vaddr;
    uint64_t paddr;
    uint64_t filesz;
    uint64_t memsz;
    uint64_t align;
} __attribute__((packed));

bool elf_load(uint64_t space, const void *data, size_t size, uint64_t *entry) {
    const uint8_t *bytes = data;
    const struct elf64_header *h = data;
    if (size < sizeof(*h) || bytes[0] != 0x7f || bytes[1] != 'E' || bytes[2] != 'L'
     || bytes[3] != 'F' || bytes[4] != 2 /* 64 bits */ || bytes[5] != 1 /* little endian */
     || h->type != 2 /* ejecutable */ || h->machine != 0x3e /* x86-64 */
     || h->phentsize != sizeof(struct elf64_phdr)
     || h->phoff + (uint64_t)h->phnum * sizeof(struct elf64_phdr) > size) {
        return false;
    }

    for (uint16_t i = 0; i < h->phnum; i++) {
        const struct elf64_phdr *ph = (const void *)(bytes + h->phoff + i * sizeof(*ph));
        if (ph->type != PT_LOAD || ph->memsz == 0) {
            continue;
        }
        if (ph->filesz > ph->memsz || ph->offset + ph->filesz > size
         || ph->vaddr >= USER_LIMIT || ph->memsz > USER_LIMIT - ph->vaddr) {
            return false;
        }

        uint64_t flags = VMM_USER;
        if (ph->flags & PF_W) flags |= VMM_WRITE;
        if (!(ph->flags & PF_X)) flags |= VMM_NO_EXEC;

        uint64_t start = ph->vaddr & ~(PAGE_SIZE - 1);
        uint64_t end = (ph->vaddr + ph->memsz + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
        for (uint64_t page = start; page < end; page += PAGE_SIZE) {
            uint64_t phys = vmm_lookup_in(space, page, NULL);
            if (phys == 0) {
                phys = pmm_alloc_page(); /* Ya viene a cero: sirve para .bss. */
                if (phys == 0) {
                    return false;
                }
                vmm_map_in(space, page, phys, flags);
            }
            /* Copiar la parte del archivo que cae en esta página. */
            uint64_t seg_lo = ph->vaddr, seg_hi = ph->vaddr + ph->filesz;
            uint64_t lo = page > seg_lo ? page : seg_lo;
            uint64_t hi = page + PAGE_SIZE < seg_hi ? page + PAGE_SIZE : seg_hi;
            if (lo < hi) {
                memcpy((uint8_t *)phys_to_virt(phys & ~(PAGE_SIZE - 1)) + (lo - page),
                       bytes + ph->offset + (lo - ph->vaddr), hi - lo);
            }
        }
    }

    if (h->entry == 0 || h->entry >= USER_LIMIT) {
        return false;
    }
    *entry = h->entry;
    return true;
}
