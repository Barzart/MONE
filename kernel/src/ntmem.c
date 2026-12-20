/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Memoria virtual de los programas de Windows y secciones (archivos e
 * imágenes proyectados en memoria).
 *
 * Cada proceso tiene una lista de regiones reservadas, ordenada por
 * dirección. Una región guarda la protección PAGE_* de cada página; 0 quiere
 * decir reservada pero sin memoria. Las páginas se asignan (a cero) cuando se
 * piden con MEM_COMMIT. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "console.h"
#include "heap.h"
#include "nt.h"
#include "ntsection.h"
#include "pe.h"
#include "pmm.h"
#include "process.h"
#include "random.h"
#include "sched.h"
#include "usercopy.h"
#include "vmm.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

#define PAGE_MASK (PAGE_SIZE - 1)
/* Límite de una sola reserva: la tabla de protecciones ocupa 4 bytes por página. */
#define MAX_RESERVE (8ULL * 1024 * 1024 * 1024)

static uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }
static uint64_t align_down(uint64_t v, uint64_t a) { return v & ~(a - 1); }

static bool valid_prot(uint32_t prot) {
    uint32_t base = prot & 0xff;
    if (prot & ~(0xffu | PAGE_GUARD | PAGE_NOCACHE | PAGE_WRITECOMBINE)) return false;
    return base != 0 && (base & (base - 1)) == 0;
}

/* Bits de la tabla de páginas para una protección; *access = false si no se puede tocar. */
static uint64_t prot_flags(uint32_t prot, bool *access) {
    uint32_t base = prot & 0xff;
    *access = !(base == PAGE_NOACCESS || (prot & PAGE_GUARD));
    switch (base) {
    case PAGE_READONLY:          return VMM_USER | VMM_NO_EXEC;
    case PAGE_READWRITE:
    case PAGE_WRITECOPY:         return VMM_USER | VMM_WRITE | VMM_NO_EXEC;
    case PAGE_EXECUTE:
    case PAGE_EXECUTE_READ:      return VMM_USER;
    case PAGE_EXECUTE_READWRITE:
    case PAGE_EXECUTE_WRITECOPY: return VMM_USER | VMM_WRITE;
    default:                     return VMM_USER | VMM_NO_EXEC;
    }
}

struct uvm_region *uvm_find(struct process *p, uint64_t addr) {
    for (struct uvm_region *r = p->regions; r != NULL; r = r->next) {
        if (addr >= r->base && addr - r->base < r->size) return r;
        if (r->base > addr) break;
    }
    return NULL;
}

static bool range_free(struct process *p, uint64_t base, uint64_t size) {
    if (base < NT_USER_MIN || base >= NT_USER_MAX || size > NT_USER_MAX - base) return false;
    for (struct uvm_region *r = p->regions; r != NULL; r = r->next) {
        if (base < r->base + r->size && r->base < base + size) return false;
    }
    return true;
}

static uint64_t find_free_from(struct process *p, uint64_t size, bool top_down, uint64_t start) {
    uint64_t best = 0;
    uint64_t gap_start = start;
    for (struct uvm_region *r = p->regions;; r = r->next) {
        uint64_t gap_end = r != NULL ? r->base : NT_USER_MAX;
        uint64_t lo = align_up(gap_start, NT_ALLOC_GRANULARITY);
        if (gap_end > lo && gap_end - lo >= size) {
            if (!top_down) return lo;
            best = align_down(gap_end - size, NT_ALLOC_GRANULARITY);
        }
        if (r == NULL) break;
        if (r->base + r->size > gap_start) gap_start = r->base + r->size;
    }
    return best;
}

/* Busca hueco desde un punto al azar del proceso (ASLR "de abajo hacia
 * arriba", como Windows); si no hay, desde el principio. */
static uint64_t find_free(struct process *p, uint64_t size, bool top_down) {
    uint64_t base = find_free_from(p, size, top_down, NT_USER_MIN + p->aslr_bottom);
    return base != 0 ? base : find_free_from(p, size, top_down, NT_USER_MIN);
}

struct uvm_region *uvm_reserve(struct process *p, uint64_t base, uint64_t size, uint32_t type,
                               uint32_t prot, bool top_down) {
    size = align_up(size, PAGE_SIZE);
    if (size == 0 || size > MAX_RESERVE) return NULL;
    if (base == 0) {
        base = find_free(p, size, top_down);
        if (base == 0) return NULL;
    } else if ((base & PAGE_MASK) != 0 || !range_free(p, base, size)) {
        return NULL;
    }
    struct uvm_region *r = kzalloc(sizeof(*r));
    if (r == NULL) return NULL;
    r->prot = kzalloc((size / PAGE_SIZE) * sizeof(uint32_t));
    if (r->prot == NULL) {
        kfree(r);
        return NULL;
    }
    r->base = base;
    r->size = size;
    r->type = type;
    r->alloc_prot = prot;
    struct uvm_region **link = &p->regions;
    while (*link != NULL && (*link)->base < base) link = &(*link)->next;
    r->next = *link;
    *link = r;
    return r;
}

/* Asigna (o cambia la protección de) las páginas de [addr, addr+size) en r. */
static ntstatus commit_in(struct process *p, struct uvm_region *r, uint64_t addr, uint64_t size, uint32_t prot) {
    bool access;
    uint64_t flags = prot_flags(prot, &access);
    for (uint64_t va = addr; va < addr + size; va += PAGE_SIZE) {
        uint64_t i = (va - r->base) / PAGE_SIZE;
        uint64_t phys = vmm_page_in(p->space, va);
        bool shared = false;
        if (r->prot[i] == 0 || phys == 0) {
            phys = pmm_alloc_page();
            if (phys == 0) return STATUS_NO_MEMORY;
        } else {
            /* Una página compartida (de una sección) sigue siéndolo: si no, se
             * liberaría al cerrar el programa mientras otros la usan. */
            shared = vmm_page_shared(p->space, va);
        }
        vmm_set_page(p->space, va, phys, flags, access, shared);
        r->prot[i] = prot;
    }
    return STATUS_SUCCESS;
}

ntstatus uvm_commit(struct process *p, uint64_t addr, uint64_t size, uint32_t prot) {
    struct uvm_region *r = uvm_find(p, addr);
    if (r == NULL || size > r->base + r->size - addr) return STATUS_CONFLICTING_ADDRESSES;
    return commit_in(p, r, addr, size, prot);
}

static void free_pages(struct process *p, struct uvm_region *r, uint64_t addr, uint64_t size) {
    for (uint64_t va = addr; va < addr + size; va += PAGE_SIZE) {
        bool shared = false;
        uint64_t phys = vmm_take_page(p->space, va, &shared);
        if (phys != 0 && !shared) pmm_free_page(phys);
        r->prot[(va - r->base) / PAGE_SIZE] = 0;
    }
}

void uvm_release(struct process *p, struct uvm_region *r) {
    free_pages(p, r, r->base, r->size);
    struct uvm_region **link = &p->regions;
    while (*link != NULL && *link != r) link = &(*link)->next;
    if (*link == r) *link = r->next;
    if (r->section != NULL) ntobj_unref(&r->section->obj);
    kfree(r->prot);
    kfree(r);
}

/* Al terminar el proceso: las páginas se liberan con el espacio de memoria. */
void uvm_destroy(struct process *p) {
    while (p->regions != NULL) {
        struct uvm_region *r = p->regions;
        p->regions = r->next;
        if (r->section != NULL) ntobj_unref(&r->section->obj);
        kfree(r->prot);
        kfree(r);
    }
}

uint64_t uvm_alloc(struct process *p, uint64_t size, uint32_t prot) {
    struct uvm_region *r = uvm_reserve(p, 0, size, MEM_PRIVATE, prot, false);
    if (r == NULL) return 0;
    if (commit_in(p, r, r->base, r->size, prot) != STATUS_SUCCESS) {
        uvm_release(p, r);
        return 0;
    }
    return r->base;
}

static bool uvm_access(struct process *p, uint64_t va, uint8_t *buf, size_t n, bool write) {
    while (n > 0) {
        uint64_t phys = vmm_page_in(p->space, va & ~PAGE_MASK);
        if (phys == 0) return false;
        size_t off = va & PAGE_MASK, chunk = PAGE_SIZE - off;
        if (chunk > n) chunk = n;
        uint8_t *k = (uint8_t *)phys_to_virt(phys) + off;
        if (write) memcpy(k, buf, chunk); else memcpy(buf, k, chunk);
        va += chunk;
        buf += chunk;
        n -= chunk;
    }
    return true;
}

bool uvm_write(struct process *p, uint64_t va, const void *src, size_t n) {
    return uvm_access(p, va, (uint8_t *)src, n, true);
}

bool uvm_read(struct process *p, uint64_t va, void *dst, size_t n) {
    return uvm_access(p, va, dst, n, false);
}

/* --- Imágenes --- */

/* ASLR: un .exe o .dll que admite moverse (DYNAMIC_BASE, con sus
 * reubicaciones) va a una base al azar en cada proceso, así un atacante no
 * sabe de antemano dónde está su código. Los de "alta entropía" pueden ir
 * en cualquier parte de los 128 TiB; los demás, por debajo de 2 GiB, porque
 * algunos programas viejos guardan direcciones en 32 bits. */
static struct uvm_region *reserve_random_image(struct process *p, const uint8_t *file, size_t size,
                                               uint32_t isize) {
    uint16_t characteristics = 0, dll_characteristics = 0;
    if (!pe_image_flags(file, size, &characteristics, &dll_characteristics)) return NULL;
    if (!(dll_characteristics & 0x0040) || (characteristics & 0x0001) || !pe_has_relocations(file, size)) {
        return NULL; /* Sin DYNAMIC_BASE o sin reubicaciones: a su base fija. */
    }
    bool high = (dll_characteristics & 0x0020) && (characteristics & 0x0020);
    uint64_t lo = high ? 0x100000000ULL : 0x10000000ULL;
    uint64_t hi = high ? 0x7ff000000000ULL : 0x70000000ULL;
    if (isize >= hi - lo) return NULL;
    uint64_t slots = (hi - lo - isize) / NT_ALLOC_GRANULARITY;
    for (int tries = 0; tries < 16; tries++) {
        uint64_t r;
        random_bytes(&r, sizeof(r));
        uint64_t base = lo + (r % slots) * NT_ALLOC_GRANULARITY;
        struct uvm_region *reg = uvm_reserve(p, base, isize, MEM_IMAGE, PAGE_EXECUTE_WRITECOPY, false);
        if (reg != NULL) return reg;
    }
    return NULL;
}

ntstatus uvm_map_image(struct process *p, const uint8_t *file, size_t size, uint64_t *base,
                       uint64_t *image_size, struct nt_section *section) {
    uint32_t isize = pe_image_size(file, size);
    uint64_t preferred = pe_preferred_base(file, size);
    if (isize == 0) return STATUS_INVALID_IMAGE_FORMAT;
    uint64_t want = *base != 0 ? *base : preferred;
    struct uvm_region *r = NULL;
    if (*base == 0) r = reserve_random_image(p, file, size, isize);
    if (r == NULL && want != 0 && (want & (NT_ALLOC_GRANULARITY - 1)) == 0) {
        r = uvm_reserve(p, want, isize, MEM_IMAGE, PAGE_EXECUTE_WRITECOPY, false);
    }
    if (r == NULL && *base == 0) {
        r = uvm_reserve(p, 0, isize, MEM_IMAGE, PAGE_EXECUTE_WRITECOPY, true);
    }
    if (r == NULL) return STATUS_CONFLICTING_ADDRESSES;
    uint32_t *prots = kmalloc((isize / PAGE_SIZE) * sizeof(uint32_t));
    uint32_t built_size = 0;
    uint8_t *img = prots != NULL ? pe_build(file, size, r->base, &built_size, prots) : NULL;
    if (img == NULL) {
        kfree(prots);
        uvm_release(p, r);
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    ntstatus st = STATUS_SUCCESS;
    for (uint32_t i = 0; i < isize / PAGE_SIZE && st == STATUS_SUCCESS; i++) {
        uint64_t va = r->base + (uint64_t)i * PAGE_SIZE;
        st = commit_in(p, r, va, PAGE_SIZE, prots[i]);
        if (st == STATUS_SUCCESS) uvm_write(p, va, img + (uint64_t)i * PAGE_SIZE, PAGE_SIZE);
    }
    kfree(img);
    kfree(prots);
    if (st != STATUS_SUCCESS) {
        uvm_release(p, r);
        return st;
    }
    if (section != NULL) {
        ntobj_ref(&section->obj);
        r->section = section;
    }
    *base = r->base;
    *image_size = isize;
    return r->base == preferred ? STATUS_SUCCESS : STATUS_IMAGE_NOT_AT_BASE;
}

/* --- Llamadas al sistema --- */

/* Solo se trabaja sobre el proceso actual (todavía no hay acceso a otros). */
static bool current_process(uint64_t handle) {
    if (handle == NT_CURRENT_PROCESS) return true;
    struct process *p = process_current();
    struct ntobj *o = nt_handle_get(p, handle, NT_PROCESS);
    return o != NULL && o == p->self;
}

/* NtAllocateVirtualMemory(process, *base, zero_bits, *size, type, prot) */
ntstatus nt_NtAllocateVirtualMemory(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct process *p = process_current();
    uint64_t base, size;
    uint32_t type = (uint32_t)a[4], prot = (uint32_t)a[5];
    if (!current_process(a[0])) return STATUS_NOT_IMPLEMENTED;
    if (!get_user64(a[1], &base) || !get_user64(a[3], &size)) return STATUS_ACCESS_VIOLATION;
    if (type & MEM_RESET) return STATUS_SUCCESS;
    if (!(type & (MEM_COMMIT | MEM_RESERVE)) || size == 0) return STATUS_INVALID_PARAMETER;
    if (!valid_prot(prot)) return STATUS_INVALID_PAGE_PROTECTION;
    if (base == 0 || (type & MEM_RESERVE)) {
        uint64_t start = align_down(base, NT_ALLOC_GRANULARITY);
        uint64_t end = align_up(base + size, PAGE_SIZE);
        if (base != 0 && end <= start) return STATUS_INVALID_PARAMETER;
        struct uvm_region *r = uvm_reserve(p, start, base != 0 ? end - start : size, MEM_PRIVATE, prot,
                                           (type & MEM_TOP_DOWN) != 0);
        if (r == NULL) return base != 0 ? STATUS_CONFLICTING_ADDRESSES : STATUS_NO_MEMORY;
        if (type & MEM_COMMIT) {
            ntstatus st = commit_in(p, r, r->base, r->size, prot);
            if (st != STATUS_SUCCESS) {
                uvm_release(p, r);
                return st;
            }
        }
        base = r->base;
        size = r->size;
    } else {
        uint64_t start = align_down(base, PAGE_SIZE);
        uint64_t end = align_up(base + size, PAGE_SIZE);
        struct uvm_region *r = uvm_find(p, start);
        if (r == NULL || end <= start || end > r->base + r->size) return STATUS_CONFLICTING_ADDRESSES;
        ntstatus st = commit_in(p, r, start, end - start, prot);
        if (st != STATUS_SUCCESS) return st;
        base = start;
        size = end - start;
    }
    if (!put_user64(a[1], base) || !put_user64(a[3], size)) return STATUS_ACCESS_VIOLATION;
    return STATUS_SUCCESS;
}

/* NtAllocateVirtualMemoryEx(process, *base, *size, type, prot, params, count) */
ntstatus nt_NtAllocateVirtualMemoryEx(struct interrupt_frame *f, const uint64_t *a) {
    uint64_t b[6] = { a[0], a[1], 0, a[2], a[3], a[4] };
    if ((uint32_t)a[6] != 0) return STATUS_NOT_IMPLEMENTED; /* Parámetros extendidos. */
    return nt_NtAllocateVirtualMemory(f, b);
}

/* NtFreeVirtualMemory(process, *base, *size, type) */
ntstatus nt_NtFreeVirtualMemory(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct process *p = process_current();
    uint64_t base, size;
    uint32_t type = (uint32_t)a[3];
    if (!current_process(a[0])) return STATUS_NOT_IMPLEMENTED;
    if (!get_user64(a[1], &base) || !get_user64(a[2], &size)) return STATUS_ACCESS_VIOLATION;
    struct uvm_region *r = uvm_find(p, base);
    if (r == NULL || r->type != MEM_PRIVATE || r->locked) return STATUS_MEMORY_NOT_ALLOCATED;
    if (type == MEM_RELEASE) {
        if (base != r->base || (size != 0 && size != r->size)) return STATUS_UNABLE_TO_FREE_VM;
        base = r->base;
        size = r->size;
        uvm_release(p, r);
    } else if (type == MEM_DECOMMIT) {
        uint64_t start = align_down(base, PAGE_SIZE);
        uint64_t end = size == 0 ? r->base + r->size : align_up(base + size, PAGE_SIZE);
        if (end > r->base + r->size || end <= start) return STATUS_UNABLE_TO_FREE_VM;
        free_pages(p, r, start, end - start);
        base = start;
        size = end - start;
    } else {
        return STATUS_INVALID_PARAMETER;
    }
    put_user64(a[1], base);
    put_user64(a[2], size);
    return STATUS_SUCCESS;
}

/* NtProtectVirtualMemory(process, *base, *size, new_prot, *old_prot) */
ntstatus nt_NtProtectVirtualMemory(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct process *p = process_current();
    uint64_t base, size;
    uint32_t prot = (uint32_t)a[3];
    if (!current_process(a[0])) return STATUS_NOT_IMPLEMENTED;
    if (!get_user64(a[1], &base) || !get_user64(a[2], &size)) return STATUS_ACCESS_VIOLATION;
    if (!valid_prot(prot)) return STATUS_INVALID_PAGE_PROTECTION;
    uint64_t start = align_down(base, PAGE_SIZE);
    uint64_t end = align_up(base + (size == 0 ? 1 : size), PAGE_SIZE);
    struct uvm_region *r = uvm_find(p, start);
    if (r == NULL || end > r->base + r->size || end <= start) return STATUS_CONFLICTING_ADDRESSES;
    if (r->locked) return STATUS_INVALID_PAGE_PROTECTION;
    for (uint64_t va = start; va < end; va += PAGE_SIZE) {
        if (r->prot[(va - r->base) / PAGE_SIZE] == 0) return STATUS_NOT_LOCKED; /* Sin memoria. */
    }
    uint32_t old = r->prot[(start - r->base) / PAGE_SIZE];
    ntstatus st = commit_in(p, r, start, end - start, prot);
    if (st != STATUS_SUCCESS) return st;
    put_user64(a[1], start);
    put_user64(a[2], end - start);
    if (!put_user32(a[4], old)) return STATUS_ACCESS_VIOLATION;
    return STATUS_SUCCESS;
}

static void put32_at(uint8_t *b, uint32_t v) { memcpy(b, &v, 4); }
static void put64_at(uint8_t *b, uint64_t v) { memcpy(b, &v, 8); }

/* NtQueryVirtualMemory(process, addr, class, buffer, length, *ret_len) */
ntstatus nt_NtQueryVirtualMemory(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct process *p = process_current();
    uint64_t addr = a[1];
    uint32_t cls = (uint32_t)a[2];
    if (!current_process(a[0])) return STATUS_NOT_IMPLEMENTED;
    if (cls == 2) {
        /* MemoryMappedFilenameInformation: nombre del archivo proyectado. */
        struct uvm_region *r = uvm_find(p, addr);
        if (r == NULL || r->section == NULL || r->section->nt_name[0] == 0) return STATUS_INVALID_ADDRESS;
        return nt_put_unicode_result(r->section->nt_name, a[3], a[4], a[5], true);
    }
    if (cls != 0) return STATUS_INVALID_INFO_CLASS;
    if (a[4] < 0x30) return STATUS_INFO_LENGTH_MISMATCH;
    if (addr >= NT_USER_MAX) return STATUS_INVALID_PARAMETER;
    uint8_t mbi[0x30];
    memset(mbi, 0, sizeof(mbi));
    uint64_t page = align_down(addr, PAGE_SIZE);
    struct uvm_region *r = uvm_find(p, page);
    put64_at(mbi + 0x00, page);
    if (r == NULL) {
        uint64_t next = NT_USER_MAX;
        for (struct uvm_region *n = p->regions; n != NULL; n = n->next) {
            if (n->base > page) {
                next = n->base;
                break;
            }
        }
        put64_at(mbi + 0x18, next - page);
        put32_at(mbi + 0x20, MEM_FREE);
        put32_at(mbi + 0x24, PAGE_NOACCESS);
    } else {
        uint64_t i = (page - r->base) / PAGE_SIZE, n = r->size / PAGE_SIZE, j = i;
        uint32_t prot = r->prot[i];
        while (j < n && r->prot[j] == prot) j++;
        put64_at(mbi + 0x08, r->base);
        put32_at(mbi + 0x10, r->alloc_prot);
        put64_at(mbi + 0x18, (j - i) * PAGE_SIZE);
        put32_at(mbi + 0x20, prot != 0 ? MEM_COMMIT : MEM_RESERVE);
        put32_at(mbi + 0x24, prot);
        put32_at(mbi + 0x28, r->type);
    }
    if (!copy_to_user(a[3], mbi, sizeof(mbi))) return STATUS_ACCESS_VIOLATION;
    if (a[5] != 0) put_user64(a[5], sizeof(mbi));
    return STATUS_SUCCESS;
}

/* NtReadVirtualMemory(process, addr, buffer, size, *read) / NtWriteVirtualMemory */
static ntstatus rw_virtual(const uint64_t *a, bool write) {
    if (!current_process(a[0])) return STATUS_NOT_IMPLEMENTED;
    uint64_t done = 0;
    uint8_t buf[256];
    while (done < a[3]) {
        size_t chunk = a[3] - done < sizeof(buf) ? a[3] - done : sizeof(buf);
        uint64_t from = write ? a[2] + done : a[1] + done, to = write ? a[1] + done : a[2] + done;
        if (!copy_from_user(buf, from, chunk) || !copy_to_user(to, buf, chunk)) break;
        done += chunk;
    }
    if (a[4] != 0) put_user64(a[4], done);
    return done == a[3] ? STATUS_SUCCESS : STATUS_PARTIAL_COPY;
}

ntstatus nt_NtReadVirtualMemory(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    return rw_virtual(a, false);
}

ntstatus nt_NtWriteVirtualMemory(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    return rw_virtual(a, true);
}

ntstatus nt_NtFlushInstructionCache(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    (void)a;
    return STATUS_SUCCESS; /* x86 mantiene la caché de instrucciones coherente. */
}

ntstatus nt_NtFlushProcessWriteBuffers(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    (void)a;
    return STATUS_SUCCESS;
}

/* --- Secciones --- */

static void section_destroy(struct ntobj *o) {
    struct nt_section *s = (struct nt_section *)o;
    if (s->owns_data) kfree((void *)s->data);
    if (s->pages != NULL) {
        for (uint64_t i = 0; i < s->npages; i++) {
            if (s->pages[i] != 0) pmm_free_page(s->pages[i]);
        }
        kfree(s->pages);
    }
    kfree(s);
}

/* NtCreateSection(*handle, access, attr, *max_size, prot, attributes, file) */
ntstatus nt_NtCreateSection(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct process *p = process_current();
    uint32_t prot = (uint32_t)a[4], attrs = (uint32_t)a[5];
    uint64_t max_size = 0;
    if (a[3] != 0 && !get_user64(a[3], &max_size)) return STATUS_ACCESS_VIOLATION;
    if (a[2] != 0) {
        /* Secciones con nombre (memoria compartida entre procesos): todavía no. */
        uint64_t name = 0;
        if (!get_user64(a[2] + 16, &name)) return STATUS_ACCESS_VIOLATION;
        if (name != 0) return STATUS_NOT_IMPLEMENTED;
    }
    struct nt_section *s = kzalloc(sizeof(*s));
    if (s == NULL) return STATUS_NO_MEMORY;
    ntobj_init(&s->obj, NT_SECTION, section_destroy);
    s->prot = prot;
    s->image = (attrs & 0x01000000) != 0; /* SEC_IMAGE */
    ntstatus st = STATUS_SUCCESS;
    if (a[6] != 0) {
        st = nt_file_section_data(p, a[6], s);
        if (st == STATUS_SUCCESS && s->image) {
            if (!pe_image_info(s->data, s->size, s->info)) st = STATUS_INVALID_IMAGE_NOT_MZ;
        }
        if (st == STATUS_SUCCESS && !s->image) {
            if (max_size == 0) max_size = s->size;
            if (max_size > s->size) st = STATUS_SECTION_TOO_BIG; /* No se agranda el archivo. */
        }
        s->max_size = max_size;
    } else if (s->image || max_size == 0) {
        st = STATUS_INVALID_PARAMETER;
    } else {
        /* Memoria compartida sin archivo: páginas propias de la sección. */
        s->max_size = align_up(max_size, PAGE_SIZE);
        s->npages = s->max_size / PAGE_SIZE;
        if (s->max_size > MAX_RESERVE) st = STATUS_SECTION_TOO_BIG;
        else if ((s->pages = kzalloc(s->npages * sizeof(uint64_t))) == NULL) st = STATUS_NO_MEMORY;
        for (uint64_t i = 0; st == STATUS_SUCCESS && i < s->npages; i++) {
            if ((s->pages[i] = pmm_alloc_page()) == 0) st = STATUS_NO_MEMORY;
        }
    }
    if (st != STATUS_SUCCESS) {
        section_destroy(&s->obj);
        return st;
    }
    uint64_t h;
    st = nt_handle_new(p, &s->obj, &h);
    ntobj_unref(&s->obj);
    if (st != STATUS_SUCCESS) return st;
    if (!put_user64(a[0], h)) {
        nt_handle_close(p, h);
        return STATUS_ACCESS_VIOLATION;
    }
    return STATUS_SUCCESS;
}

ntstatus nt_NtCreateSectionEx(struct interrupt_frame *f, const uint64_t *a) {
    if ((uint32_t)a[8] != 0) return STATUS_NOT_IMPLEMENTED;
    return nt_NtCreateSection(f, a);
}

/* NtOpenSection(*handle, access, attr): no hay secciones con nombre. */
ntstatus nt_NtOpenSection(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    (void)a;
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

/* NtQuerySection(handle, class, buffer, length, *ret_len) */
ntstatus nt_NtQuerySection(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct nt_section *s = (struct nt_section *)nt_handle_get(process_current(), a[0], NT_SECTION);
    if (s == NULL) return STATUS_INVALID_HANDLE;
    if (a[1] == 0) { /* SectionBasicInformation */
        uint8_t info[0x18];
        memset(info, 0, sizeof(info));
        put32_at(info + 0x08, s->image ? 0x01000000 : 0x08000000);
        put64_at(info + 0x10, s->image ? pe_image_size(s->data, s->size) : s->max_size);
        if (a[3] < sizeof(info)) return STATUS_INFO_LENGTH_MISMATCH;
        if (!copy_to_user(a[2], info, sizeof(info))) return STATUS_ACCESS_VIOLATION;
        if (a[4] != 0) put_user64(a[4], sizeof(info));
        return STATUS_SUCCESS;
    }
    if (a[1] == 1) { /* SectionImageInformation */
        if (!s->image) return STATUS_SECTION_NOT_IMAGE;
        if (a[3] < sizeof(s->info)) return STATUS_INFO_LENGTH_MISMATCH;
        if (!copy_to_user(a[2], s->info, sizeof(s->info))) return STATUS_ACCESS_VIOLATION;
        if (a[4] != 0) put_user64(a[4], sizeof(s->info));
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_INFO_CLASS;
}

/* Proyecta la sección en el proceso. */
ntstatus nt_map_section(struct process *p, struct nt_section *s, uint64_t *base, uint64_t offset,
                        uint64_t *view_size, uint32_t prot) {
    if (s->image) {
        uint64_t isize = 0;
        ntstatus st = uvm_map_image(p, s->data, s->size, base, &isize, s);
        if (st == STATUS_SUCCESS || st == STATUS_IMAGE_NOT_AT_BASE) *view_size = isize;
        return st;
    }
    if ((offset & (NT_ALLOC_GRANULARITY - 1)) != 0 || offset >= s->max_size) return STATUS_INVALID_PARAMETER;
    uint64_t size = *view_size != 0 ? *view_size : s->max_size - offset;
    if (size > s->max_size - offset) return STATUS_INVALID_VIEW_SIZE;
    if (!valid_prot(prot)) return STATUS_INVALID_PAGE_PROTECTION;
    struct uvm_region *r = uvm_reserve(p, *base != 0 ? align_down(*base, NT_ALLOC_GRANULARITY) : 0,
                                       size, MEM_MAPPED, prot, false);
    if (r == NULL) return *base != 0 ? STATUS_CONFLICTING_ADDRESSES : STATUS_NO_MEMORY;
    bool access;
    uint64_t flags = prot_flags(prot, &access);
    for (uint64_t off = 0; off < r->size; off += PAGE_SIZE) {
        uint64_t va = r->base + off;
        if (s->pages != NULL) {
            vmm_set_page(p->space, va, s->pages[(offset + off) / PAGE_SIZE], flags, access, true);
            r->prot[off / PAGE_SIZE] = prot;
            continue;
        }
        ntstatus st = commit_in(p, r, va, PAGE_SIZE, prot);
        if (st != STATUS_SUCCESS) {
            uvm_release(p, r);
            return st;
        }
        uint64_t src = offset + off;
        if (src < s->size) {
            size_t n = s->size - src < PAGE_SIZE ? s->size - src : PAGE_SIZE;
            uvm_write(p, va, s->data + src, n);
        }
    }
    ntobj_ref(&s->obj);
    r->section = s;
    *base = r->base;
    *view_size = r->size;
    return STATUS_SUCCESS;
}

/* NtMapViewOfSection(section, process, *base, zero_bits, commit, *offset, *view_size, inherit, type, prot) */
ntstatus nt_NtMapViewOfSection(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct process *p = process_current();
    struct nt_section *s = (struct nt_section *)nt_handle_get(p, a[0], NT_SECTION);
    if (s == NULL) return STATUS_INVALID_HANDLE;
    if (!current_process(a[1])) return STATUS_NOT_IMPLEMENTED;
    uint64_t base, offset = 0, view_size;
    if (!get_user64(a[2], &base) || !get_user64(a[6], &view_size)) return STATUS_ACCESS_VIOLATION;
    if (a[5] != 0 && !get_user64(a[5], &offset)) return STATUS_ACCESS_VIOLATION;
    ntstatus st = nt_map_section(p, s, &base, offset, &view_size, (uint32_t)a[9]);
    if (st == STATUS_SUCCESS || st == STATUS_IMAGE_NOT_AT_BASE) {
        put_user64(a[2], base);
        put_user64(a[6], view_size);
    }
    return st;
}

/* NtMapViewOfSectionEx(section, process, *base, *offset, *view_size, type, prot, params, count) */
ntstatus nt_NtMapViewOfSectionEx(struct interrupt_frame *f, const uint64_t *a) {
    if ((uint32_t)a[8] != 0) return STATUS_NOT_IMPLEMENTED;
    uint64_t b[10] = { a[0], a[1], a[2], 0, 0, a[3], a[4], 2, a[5], a[6] };
    return nt_NtMapViewOfSection(f, b);
}

/* NtUnmapViewOfSection(process, base) */
ntstatus nt_NtUnmapViewOfSection(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct process *p = process_current();
    if (!current_process(a[0])) return STATUS_NOT_IMPLEMENTED;
    struct uvm_region *r = uvm_find(p, a[1]);
    if (r == NULL || r->type == MEM_PRIVATE) return STATUS_NOT_MAPPED_VIEW;
    uvm_release(p, r);
    return STATUS_SUCCESS;
}

ntstatus nt_NtUnmapViewOfSectionEx(struct interrupt_frame *f, const uint64_t *a) {
    return nt_NtUnmapViewOfSection(f, a);
}

/* NtAreMappedFilesTheSame(addr1, addr2) */
ntstatus nt_NtAreMappedFilesTheSame(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct process *p = process_current();
    struct uvm_region *r1 = uvm_find(p, a[0]), *r2 = uvm_find(p, a[1]);
    if (r1 == NULL || r2 == NULL || r1->section == NULL || r2->section == NULL) return STATUS_INVALID_ADDRESS;
    if (r1->section == r2->section) return STATUS_SUCCESS;
    if (r1->section->data != NULL && r1->section->data == r2->section->data) return STATUS_SUCCESS;
    return STATUS_NOT_SAME_DEVICE;
}
