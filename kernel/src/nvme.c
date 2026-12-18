/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Controlador NVMe con una cola de administración y una cola de E/S, una
 * orden a la vez y espera activa, como el de AHCI. Las interrupciones (MSI-X)
 * y varias colas por procesador vendrán cuando el rendimiento importe. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "block.h"
#include "console.h"
#include "heap.h"
#include "nvme.h"
#include "pci.h"
#include "pmm.h"
#include "sched.h"
#include "vmm.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

/* Registros del controlador. */
#define REG_CAP   0x00
#define REG_VS    0x08
#define REG_INTMS 0x0c
#define REG_CC    0x14
#define REG_CSTS  0x1c
#define REG_AQA   0x24
#define REG_ASQ   0x28
#define REG_ACQ   0x30

#define CC_EN        (1u << 0)
#define CC_IOSQES    (6u << 16)  /* Entradas de 64 bytes en las colas de envío. */
#define CC_IOCQES    (4u << 20)  /* Entradas de 16 bytes en las de respuesta. */
#define CSTS_RDY     (1u << 0)
#define CSTS_CFS     (1u << 1)

/* Órdenes de administración. */
#define ADMIN_CREATE_SQ 0x01
#define ADMIN_CREATE_CQ 0x05
#define ADMIN_IDENTIFY  0x06
/* Órdenes de E/S. */
#define IO_FLUSH 0x00
#define IO_WRITE 0x01
#define IO_READ  0x02

#define QUEUE_SIZE 64                 /* Entradas por cola (caben en una página). */
#define DMA_PAGES  16                 /* 64 KiB por orden como máximo. */

struct nvme_queue {
    volatile uint32_t *sq;            /* 16 palabras por entrada. */
    volatile uint32_t *cq;            /* 4 palabras por entrada. */
    uint64_t sq_phys, cq_phys;
    volatile uint32_t *sq_doorbell, *cq_doorbell;
    uint16_t sq_tail, cq_head;
    uint8_t phase;
    uint16_t next_id;
};

struct nvme_ctrl {
    volatile uint8_t *regs;
    uint64_t timeout_loops;
    struct nvme_queue admin, io;
    uint64_t dma_phys[DMA_PAGES];
    uint64_t prp_list_phys;
    uint32_t max_sectors;             /* Por orden, según el disco y DMA_PAGES. */
    volatile bool busy;
    char model[41];
};

struct nvme_ns {
    struct nvme_ctrl *ctrl;
    uint32_t nsid;
    struct block_device dev;
};

static inline uint32_t rd32(struct nvme_ctrl *c, uint32_t reg) {
    return *(volatile uint32_t *)(c->regs + reg);
}

static inline uint64_t rd64(struct nvme_ctrl *c, uint32_t reg) {
    return (uint64_t)rd32(c, reg) | ((uint64_t)rd32(c, reg + 4) << 32);
}

static inline void wr32(struct nvme_ctrl *c, uint32_t reg, uint32_t value) {
    *(volatile uint32_t *)(c->regs + reg) = value;
}

static inline void wr64(struct nvme_ctrl *c, uint32_t reg, uint64_t value) {
    wr32(c, reg, (uint32_t)value);
    wr32(c, reg + 4, (uint32_t)(value >> 32));
}

static bool wait_ready(struct nvme_ctrl *c, bool ready) {
    for (uint64_t i = 0; i < c->timeout_loops; i++) {
        uint32_t csts = rd32(c, REG_CSTS);
        if (csts & CSTS_CFS) {
            return false;
        }
        if (((csts & CSTS_RDY) != 0) == ready) {
            return true;
        }
    }
    return false;
}

static bool queue_alloc(struct nvme_queue *q) {
    q->sq_phys = pmm_alloc_page();
    q->cq_phys = pmm_alloc_page();
    if (q->sq_phys == 0 || q->cq_phys == 0) {
        return false;
    }
    q->sq = phys_to_virt(q->sq_phys);
    q->cq = phys_to_virt(q->cq_phys);
    memset((void *)q->sq, 0, PAGE_SIZE);
    memset((void *)q->cq, 0, PAGE_SIZE);
    q->sq_tail = 0;
    q->cq_head = 0;
    q->phase = 1;
    return true;
}

static void queue_doorbells(struct nvme_ctrl *c, struct nvme_queue *q, int qid) {
    uint32_t stride = 4u << ((rd64(c, REG_CAP) >> 32) & 0xf);
    q->sq_doorbell = (volatile uint32_t *)(c->regs + 0x1000 + (2 * qid) * stride);
    q->cq_doorbell = (volatile uint32_t *)(c->regs + 0x1000 + (2 * qid + 1) * stride);
}

/* Envía una orden (16 palabras) y espera su respuesta. Devuelve true si salió bien. */
static bool submit(struct nvme_ctrl *c, struct nvme_queue *q, uint32_t cmd[16], uint32_t *result) {
    uint16_t id = q->next_id++;
    cmd[0] = (cmd[0] & 0xffff) | ((uint32_t)id << 16);
    volatile uint32_t *slot = q->sq + q->sq_tail * 16;
    for (int i = 0; i < 16; i++) {
        slot[i] = cmd[i];
    }
    q->sq_tail = (uint16_t)((q->sq_tail + 1) % QUEUE_SIZE);
    __asm__ volatile ("mfence" ::: "memory");
    *q->sq_doorbell = q->sq_tail;

    for (uint64_t i = 0; i < c->timeout_loops; i++) {
        volatile uint32_t *cqe = q->cq + q->cq_head * 4;
        uint32_t dw3 = cqe[3];
        if (((dw3 >> 16) & 1) != q->phase) {
            continue;
        }
        uint32_t dw0 = cqe[0];
        q->cq_head = (uint16_t)((q->cq_head + 1) % QUEUE_SIZE);
        if (q->cq_head == 0) {
            q->phase ^= 1;
        }
        *q->cq_doorbell = q->cq_head;
        if ((dw3 & 0xffff) != id) {
            continue; /* Respuesta de otra orden (no debería pasar: hay una a la vez). */
        }
        if (result != NULL) {
            *result = dw0;
        }
        return ((dw3 >> 17) & 0x7fff) == 0;
    }
    kprintf("NVMe: la orden %u no respondio a tiempo\n", cmd[0] & 0xff);
    return false;
}

static void lock(struct nvme_ctrl *c) {
    for (;;) {
        uint64_t flags = console_lock(); /* Solo desactiva interrupciones. */
        if (!c->busy) {
            c->busy = true;
            console_unlock(flags);
            return;
        }
        console_unlock(flags);
        thread_yield();
    }
}

static void unlock(struct nvme_ctrl *c) {
    c->busy = false;
}

/* Rellena PRP1 y PRP2 para bytes de datos en las páginas DMA. */
static void set_prps(struct nvme_ctrl *c, uint32_t cmd[16], uint32_t bytes) {
    uint32_t pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t prp1 = c->dma_phys[0], prp2 = 0;
    if (pages == 2) {
        prp2 = c->dma_phys[1];
    } else if (pages > 2) {
        uint64_t *list = phys_to_virt(c->prp_list_phys);
        for (uint32_t i = 1; i < pages; i++) {
            list[i - 1] = c->dma_phys[i];
        }
        prp2 = c->prp_list_phys;
    }
    cmd[6] = (uint32_t)prp1;
    cmd[7] = (uint32_t)(prp1 >> 32);
    cmd[8] = (uint32_t)prp2;
    cmd[9] = (uint32_t)(prp2 >> 32);
}

static void dma_copy(struct nvme_ctrl *c, uint8_t *data, uint32_t bytes, bool to_device) {
    for (uint32_t off = 0; off < bytes; off += PAGE_SIZE) {
        uint32_t chunk = bytes - off < PAGE_SIZE ? bytes - off : PAGE_SIZE;
        uint8_t *page = phys_to_virt(c->dma_phys[off / PAGE_SIZE]);
        if (to_device) {
            memcpy(page, data + off, chunk);
        } else {
            memcpy(data + off, page, chunk);
        }
    }
}

static bool nvme_rw(struct block_device *dev, uint64_t lba, uint32_t count, void *buf, bool write) {
    struct nvme_ns *ns = dev->driver_data;
    struct nvme_ctrl *c = ns->ctrl;
    uint8_t *data = buf;
    bool ok = true;
    lock(c);
    while (ok && count > 0) {
        uint32_t n = count < c->max_sectors ? count : c->max_sectors;
        uint32_t bytes = n * dev->sector_size;
        uint32_t cmd[16] = { 0 };
        cmd[0] = write ? IO_WRITE : IO_READ;
        cmd[1] = ns->nsid;
        set_prps(c, cmd, bytes);
        cmd[10] = (uint32_t)lba;
        cmd[11] = (uint32_t)(lba >> 32);
        cmd[12] = n - 1;
        if (write) {
            dma_copy(c, data, bytes, true);
        }
        ok = submit(c, &c->io, cmd, NULL);
        if (ok && !write) {
            dma_copy(c, data, bytes, false);
        }
        data += bytes;
        lba += n;
        count -= n;
    }
    if (ok && write) {
        uint32_t cmd[16] = { 0 };
        cmd[0] = IO_FLUSH;
        cmd[1] = ns->nsid;
        ok = submit(c, &c->io, cmd, NULL);
    }
    unlock(c);
    return ok;
}

static bool nvme_read(struct block_device *dev, uint64_t lba, uint32_t count, void *buf) {
    return nvme_rw(dev, lba, count, buf, false);
}

static bool nvme_write(struct block_device *dev, uint64_t lba, uint32_t count, const void *buf) {
    return nvme_rw(dev, lba, count, (void *)buf, true);
}

static const struct block_ops nvme_ops = { .read = nvme_read, .write = nvme_write };

static bool identify(struct nvme_ctrl *c, uint32_t cns, uint32_t nsid) {
    uint32_t cmd[16] = { 0 };
    cmd[0] = ADMIN_IDENTIFY;
    cmd[1] = nsid;
    set_prps(c, cmd, PAGE_SIZE);
    cmd[10] = cns;
    return submit(c, &c->admin, cmd, NULL);
}

static bool ctrl_setup(struct nvme_ctrl *c) {
    uint64_t cap = rd64(c, REG_CAP);
    /* CAP.TO: tiempo máximo en unidades de 500 ms. Se cuenta en vueltas de espera. */
    c->timeout_loops = (((cap >> 24) & 0xff) + 1) * 20000000ull;
    uint32_t mps_min = (uint32_t)((cap >> 48) & 0xf);
    if (mps_min != 0) {
        return false; /* El controlador no admite páginas de 4 KiB. */
    }

    wr32(c, REG_CC, rd32(c, REG_CC) & ~CC_EN);
    if (!wait_ready(c, false)) {
        return false;
    }
    if (!queue_alloc(&c->admin) || !queue_alloc(&c->io)) {
        return false;
    }
    for (int i = 0; i < DMA_PAGES; i++) {
        c->dma_phys[i] = pmm_alloc_page();
        if (c->dma_phys[i] == 0) return false;
    }
    c->prp_list_phys = pmm_alloc_page();
    if (c->prp_list_phys == 0) return false;

    wr32(c, REG_AQA, ((QUEUE_SIZE - 1) << 16) | (QUEUE_SIZE - 1));
    wr64(c, REG_ASQ, c->admin.sq_phys);
    wr64(c, REG_ACQ, c->admin.cq_phys);
    wr32(c, REG_INTMS, 0xffffffff); /* Sin interrupciones: se consulta el estado. */
    wr32(c, REG_CC, CC_IOSQES | CC_IOCQES | CC_EN);
    if (!wait_ready(c, true)) {
        return false;
    }
    queue_doorbells(c, &c->admin, 0);
    queue_doorbells(c, &c->io, 1);

    /* Datos del controlador: modelo y tamaño máximo de transferencia. */
    if (!identify(c, 1, 0)) {
        return false;
    }
    const uint8_t *id = phys_to_virt(c->dma_phys[0]);
    memcpy(c->model, id + 24, 40);
    c->model[40] = '\0';
    for (int i = 39; i >= 0 && (c->model[i] == ' ' || c->model[i] == '\0'); i--) {
        c->model[i] = '\0';
    }
    uint32_t max_bytes = DMA_PAGES * PAGE_SIZE;
    uint8_t mdts = id[77];
    if (mdts != 0 && mdts < 5 && (PAGE_SIZE << mdts) < max_bytes) {
        max_bytes = PAGE_SIZE << mdts;
    }
    c->max_sectors = max_bytes / 512;

    /* Cola de E/S número 1: primero la de respuestas, luego la de envío. */
    uint32_t cmd[16] = { 0 };
    cmd[0] = ADMIN_CREATE_CQ;
    cmd[6] = (uint32_t)c->io.cq_phys;
    cmd[7] = (uint32_t)(c->io.cq_phys >> 32);
    cmd[10] = ((QUEUE_SIZE - 1) << 16) | 1;
    cmd[11] = 1; /* Contigua, sin interrupciones. */
    if (!submit(c, &c->admin, cmd, NULL)) {
        return false;
    }
    memset(cmd, 0, sizeof(cmd));
    cmd[0] = ADMIN_CREATE_SQ;
    cmd[6] = (uint32_t)c->io.sq_phys;
    cmd[7] = (uint32_t)(c->io.sq_phys >> 32);
    cmd[10] = ((QUEUE_SIZE - 1) << 16) | 1;
    cmd[11] = (1u << 16) | 1; /* Usa la cola de respuestas 1; contigua. */
    return submit(c, &c->admin, cmd, NULL);
}

/* Registra el espacio de nombres nsid si existe. */
static bool add_namespace(struct nvme_ctrl *c, uint32_t nsid) {
    if (!identify(c, 0, nsid)) {
        return false;
    }
    const uint8_t *id = phys_to_virt(c->dma_phys[0]);
    uint64_t size = 0;
    for (int i = 7; i >= 0; i--) size = (size << 8) | id[i];
    if (size == 0) {
        return false; /* Espacio de nombres inactivo. */
    }
    uint8_t format = id[26] & 0x0f;
    uint8_t lbads = id[128 + format * 4 + 2];
    if (lbads < 9 || lbads > 12) {
        return false;
    }
    struct nvme_ns *ns = kzalloc(sizeof(*ns));
    if (ns == NULL) {
        return false;
    }
    ns->ctrl = c;
    ns->nsid = nsid;
    ns->dev.ops = &nvme_ops;
    ns->dev.driver_data = ns;
    ns->dev.sector_size = 1u << lbads;
    ns->dev.sector_count = size;
    memcpy(ns->dev.model, c->model, sizeof(ns->dev.model));
    if (c->max_sectors * 512 / ns->dev.sector_size == 0) {
        return false;
    }
    block_register_disk(&ns->dev);
    return true;
}

int nvme_init(void) {
    int found = 0;
    for (int n = 0;; n++) {
        struct pci_device *pci = pci_find_class(0x01, 0x08, n);
        if (pci == NULL) {
            break;
        }
        if (pci->prog_if != 0x02 || pci->bar[0] == 0 || pci->bar_is_io[0]) {
            continue;
        }
        pci_enable_bus_master(pci);
        struct nvme_ctrl *c = kzalloc(sizeof(*c));
        if (c == NULL) {
            break;
        }
        c->regs = vmm_map_physical(pci->bar[0], 0x4000, VMM_CACHE_UNCACHED);
        c->timeout_loops = 200000000ull;
        if (!ctrl_setup(c)) {
            kprintf("Aviso: el controlador NVMe %02x:%02x.%x no responde\n", pci->bus, pci->slot, pci->function);
            continue;
        }
        /* Normalmente hay un solo espacio de nombres; se miran los primeros. */
        for (uint32_t nsid = 1; nsid <= 4; nsid++) {
            if (add_namespace(c, nsid)) {
                found++;
            }
        }
    }
    return found;
}
