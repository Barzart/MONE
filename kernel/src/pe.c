/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Cargador PE.
 *
 * Cada módulo (el .exe y cada DLL) se arma primero en memoria del kernel:
 * se copian las secciones, se aplican las reubicaciones si no puede ir en su
 * dirección preferida y se rellena su tabla de importaciones (IAT) con las
 * direcciones de las funciones de otras DLL, que se cargan del disco. Al
 * final se copian todos al espacio de memoria del proceso. En Windows este
 * trabajo lo hace ntdll en modo usuario; aquí lo hace el kernel para empezar.
 * Todavía no se llama a DllMain ni hay TLS. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "console.h"
#include "heap.h"
#include "pe.h"
#include "pmm.h"
#include "vfs.h"
#include "vmm.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

#define USER_LIMIT       0x0000800000000000ULL
#define DLL_AREA         0x00007ff000000000ULL /* Aquí se colocan las DLL. */
#define MAX_MODULES      32
#define MAX_IMAGE_SIZE   (256u * 1024 * 1024)
#define MAX_FORWARDS     8

#define DIR_EXPORT 0
#define DIR_IMPORT 1
#define DIR_RELOC  5

#define SCN_EXECUTE 0x20000000u
#define SCN_WRITE   0x80000000u

struct module {
    char name[64];
    uint8_t *img;          /* Imagen armada (memoria del kernel). */
    uint32_t size;         /* SizeOfImage */
    uint64_t base;         /* Dirección donde irá en el proceso. */
    uint32_t pe;           /* Desplazamiento de la cabecera PE. */
};

struct loader {
    uint64_t space;
    struct module mods[MAX_MODULES];
    int count;
    uint64_t next_dll_base;
};

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t le64(const uint8_t *p) { return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32); }
static void put64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static char lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static bool same_name(const char *a, const char *b) {
    while (*a != '\0' && lower(*a) == lower(*b)) {
        a++;
        b++;
    }
    return lower(*a) == lower(*b);
}

static bool str_eq(const char *a, const char *b) {
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

bool pe_is_pe(const void *data, size_t size) {
    const uint8_t *b = data;
    return size >= 0x40 && b[0] == 'M' && b[1] == 'Z';
}

/* Cabeceras de un módulo dentro de su imagen armada. */
static const uint8_t *opt(const struct module *m) { return m->img + m->pe + 24; }
static uint32_t dir_rva(const struct module *m, int i) { return le32(opt(m) + 112 + i * 8); }
static uint32_t dir_size(const struct module *m, int i) { return le32(opt(m) + 116 + i * 8); }

/* ¿Cabe [rva, rva+len) en la imagen? */
static bool in_image(const struct module *m, uint64_t rva, uint64_t len) {
    return rva <= m->size && len <= m->size - rva;
}

/* Cadena terminada en '\0' dentro de la imagen, o NULL. */
static const char *image_string(const struct module *m, uint32_t rva) {
    for (uint32_t i = rva; i < m->size; i++) {
        if (m->img[i] == '\0') return (const char *)m->img + rva;
    }
    return NULL;
}

/* Arma la imagen de un archivo PE (sin resolver importaciones). */
static bool build_image(struct module *m, const uint8_t *file, size_t size, bool want_dll) {
    if (!pe_is_pe(file, size)) return false;
    uint32_t pe = le32(file + 0x3c);
    if (pe > size || size - pe < 24 + 112 || le32(file + pe) != 0x00004550 /* "PE\0\0" */) {
        kprintf("PE: %s no es un programa de Windows valido\n", m->name);
        return false;
    }
    const uint8_t *coff = file + pe + 4;
    uint16_t machine = le16(coff), nsections = le16(coff + 2), opt_size = le16(coff + 16);
    uint16_t characteristics = le16(coff + 18);
    const uint8_t *o = coff + 20;
    if (machine != 0x8664 || le16(o) != 0x20b /* PE32+ */ || opt_size < 112 + 16 * 8
        || pe + 24 + (size_t)opt_size + nsections * 40u > size) {
        kprintf("PE: %s no es de 64 bits (x86-64)\n", m->name);
        return false;
    }
    bool is_dll = (characteristics & 0x2000) != 0;
    if (is_dll != want_dll) {
        kprintf("PE: %s %s\n", m->name, want_dll ? "no es una DLL" : "es una DLL, no un programa");
        return false;
    }
    uint32_t size_of_image = le32(o + 56), size_of_headers = le32(o + 60);
    if (size_of_image == 0 || size_of_image > MAX_IMAGE_SIZE || size_of_headers > size || size_of_headers > size_of_image) {
        return false;
    }
    m->size = (size_of_image + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    m->img = kzalloc(m->size);
    if (m->img == NULL) {
        kprintf("PE: falta memoria para %s\n", m->name);
        return false;
    }
    m->pe = pe;
    memcpy(m->img, file, size_of_headers);
    const uint8_t *sec = o + opt_size;
    for (uint16_t i = 0; i < nsections; i++, sec += 40) {
        uint32_t vsize = le32(sec + 8), va = le32(sec + 12), raw_size = le32(sec + 16), raw_ptr = le32(sec + 20);
        uint32_t copy = raw_size < vsize || vsize == 0 ? raw_size : vsize;
        if (copy == 0) continue;
        if (raw_ptr > size || copy > size - raw_ptr || !in_image(m, va, copy)) {
            kprintf("PE: seccion fuera de lugar en %s\n", m->name);
            return false;
        }
        memcpy(m->img + va, file + raw_ptr, copy);
    }
    return true;
}

/* Aplica las reubicaciones para moverlo de su base preferida a m->base. */
static bool relocate(struct module *m) {
    uint64_t preferred = le64(opt(m) + 24);
    uint64_t delta = m->base - preferred;
    if (delta == 0) return true;
    uint32_t rva = dir_rva(m, DIR_RELOC), size = dir_size(m, DIR_RELOC);
    if (le16(m->img + m->pe + 4 + 18) & 0x0001) { /* Reubicaciones quitadas al enlazar. */
        kprintf("PE: %s no se puede mover de su direccion preferida\n", m->name);
        return false;
    }
    if (rva == 0 || size == 0) {
        return true; /* No hay nada que ajustar (como hace Windows). */
    }
    if (!in_image(m, rva, size)) return false;
    uint32_t pos = 0;
    while (pos + 8 <= size) {
        const uint8_t *block = m->img + rva + pos;
        uint32_t page = le32(block), block_size = le32(block + 4);
        if (block_size < 8 || pos + block_size > size) return false;
        for (uint32_t i = 8; i + 2 <= block_size; i += 2) {
            uint16_t entry = le16(block + i);
            uint32_t type = entry >> 12, target = page + (entry & 0xfff);
            if (type == 0) continue;                 /* Relleno. */
            if (type == 10) {                        /* DIR64 */
                if (!in_image(m, target, 8)) return false;
                put64(m->img + target, le64(m->img + target) + delta);
            } else if (type == 3) {                  /* HIGHLOW (32 bits) */
                if (!in_image(m, target, 4)) return false;
                uint32_t v = le32(m->img + target) + (uint32_t)delta;
                for (int b = 0; b < 4; b++) m->img[target + b] = (uint8_t)(v >> (8 * b));
            } else {
                kprintf("PE: reubicacion de tipo %u no soportada en %s\n", type, m->name);
                return false;
            }
        }
        pos += block_size;
    }
    return true;
}

static int load_dll(struct loader *l, const char *name);

/* Dirección de una función exportada (por nombre, o por ordinal si name es NULL). */
static bool find_export(struct loader *l, int mi, const char *name, uint32_t ordinal, uint64_t *out, int depth) {
    struct module *m = &l->mods[mi];
    uint32_t rva = dir_rva(m, DIR_EXPORT), size = dir_size(m, DIR_EXPORT);
    if (rva == 0 || !in_image(m, rva, 40)) return false;
    const uint8_t *ex = m->img + rva;
    uint32_t base = le32(ex + 16), nfuncs = le32(ex + 20), nnames = le32(ex + 24);
    uint32_t funcs = le32(ex + 28), names = le32(ex + 32), ords = le32(ex + 36);
    if (!in_image(m, funcs, (uint64_t)nfuncs * 4) || !in_image(m, names, (uint64_t)nnames * 4)
        || !in_image(m, ords, (uint64_t)nnames * 2)) {
        return false;
    }
    uint32_t index = 0xffffffff;
    if (name != NULL) {
        for (uint32_t i = 0; i < nnames; i++) {
            const char *n = image_string(m, le32(m->img + names + i * 4));
            if (n != NULL && str_eq(n, name)) {
                index = le16(m->img + ords + i * 2);
                break;
            }
        }
    } else if (ordinal >= base) {
        index = ordinal - base;
    }
    if (index >= nfuncs) return false;
    uint32_t func = le32(m->img + funcs + index * 4);
    if (func == 0) return false;
    if (func >= rva && func < rva + size) {
        /* Reenviada: "OTRA.Funcion" u "OTRA.#12". */
        const char *fwd = image_string(m, func);
        if (fwd == NULL || depth >= MAX_FORWARDS) return false;
        char dll[64];
        size_t n = 0;
        while (fwd[n] != '\0' && fwd[n] != '.' && n < 59) {
            dll[n] = fwd[n];
            n++;
        }
        if (fwd[n] != '.') return false;
        memcpy(dll + n, ".dll", 5);
        const char *target = fwd + n + 1;
        int other = load_dll(l, dll);
        if (other < 0) return false;
        if (target[0] == '#') {
            uint32_t ord = 0;
            for (const char *c = target + 1; *c >= '0' && *c <= '9'; c++) ord = ord * 10 + (uint32_t)(*c - '0');
            return find_export(l, other, NULL, ord, out, depth + 1);
        }
        return find_export(l, other, target, 0, out, depth + 1);
    }
    *out = m->base + func;
    return true;
}

/* Rellena la tabla de importaciones del módulo. */
static bool resolve_imports(struct loader *l, int mi) {
    uint32_t rva = dir_rva(&l->mods[mi], DIR_IMPORT);
    if (rva == 0) return true;
    for (uint32_t d = rva;; d += 20) {
        struct module *m = &l->mods[mi];
        if (!in_image(m, d, 20)) return false;
        const uint8_t *desc = m->img + d;
        uint32_t lookup = le32(desc), name_rva = le32(desc + 12), iat = le32(desc + 16);
        if (name_rva == 0 && iat == 0) break;
        const char *dll_name = image_string(m, name_rva);
        if (dll_name == NULL) return false;
        char dll[64];
        size_t n = 0;
        for (; dll_name[n] != '\0' && n < sizeof(dll) - 1; n++) dll[n] = dll_name[n];
        dll[n] = '\0';
        int other = load_dll(l, dll);
        if (other < 0) return false;
        if (lookup == 0) lookup = iat;
        for (uint32_t i = 0;; i++) {
            if (!in_image(m, lookup + i * 8, 8) || !in_image(m, iat + i * 8, 8)) return false;
            uint64_t thunk = le64(m->img + lookup + i * 8);
            if (thunk == 0) break;
            uint64_t addr;
            bool ok;
            char fname[96];
            if (thunk & (1ull << 63)) {
                ok = find_export(l, other, NULL, (uint32_t)(thunk & 0xffff), &addr, 0);
                fname[0] = '#';
                fname[1] = '\0';
            } else {
                const char *f = image_string(m, (uint32_t)thunk + 2);
                if (f == NULL) return false;
                size_t k = 0;
                for (; f[k] != '\0' && k < sizeof(fname) - 1; k++) fname[k] = f[k];
                fname[k] = '\0';
                ok = find_export(l, other, fname, 0, &addr, 0);
            }
            if (!ok) {
                kprintf("PE: %s necesita %s de %s, que MONE todavia no tiene\n", m->name, fname, dll);
                return false;
            }
            put64(m->img + iat + i * 8, addr);
        }
    }
    return true;
}

static void copy_name(char *dst, const char *src, size_t size) {
    size_t i = 0;
    for (; src[i] != '\0' && i + 1 < size; i++) dst[i] = src[i];
    dst[i] = '\0';
}

/* Carga una DLL (o devuelve la ya cargada). Devuelve su índice o -1. */
static int load_dll(struct loader *l, const char *name) {
    for (int i = 0; i < l->count; i++) {
        if (same_name(l->mods[i].name, name)) return i;
    }
    if (l->count == MAX_MODULES) {
        kprintf("PE: demasiadas DLL\n");
        return -1;
    }
    char path[96];
    size_t n = 0;
    for (const char *c = PE_SYSTEM_DIR; *c != '\0'; c++) path[n++] = *c;
    for (const char *c = name; *c != '\0' && n + 1 < sizeof(path); c++) path[n++] = *c;
    path[n] = '\0';
    void *data;
    size_t size;
    if (!vfs_read_all(path, &data, &size)) {
        kprintf("PE: no se encontro %s (se busca en %s)\n", name, PE_SYSTEM_DIR);
        return -1;
    }
    int mi = l->count++;
    struct module *m = &l->mods[mi];
    memset(m, 0, sizeof(*m));
    copy_name(m->name, name, sizeof(m->name));
    bool ok = build_image(m, data, size, true);
    kfree(data);
    if (ok) {
        m->base = l->next_dll_base;
        l->next_dll_base += ((uint64_t)m->size + 0xffff) & ~0xffffull;
        ok = relocate(m) && resolve_imports(l, mi);
    }
    return ok ? mi : -1;
}

/* Copia la imagen armada al espacio del proceso, con los permisos de cada sección. */
static bool map_module(struct loader *l, struct module *m) {
    uint32_t pages = m->size / PAGE_SIZE;
    uint64_t *flags = kzalloc(pages * sizeof(uint64_t));
    if (flags == NULL) return false;
    for (uint32_t p = 0; p < pages; p++) flags[p] = VMM_USER | VMM_NO_EXEC; /* Cabeceras: solo lectura. */
    const uint8_t *coff = m->img + m->pe + 4;
    const uint8_t *sec = coff + 20 + le16(coff + 16);
    for (uint16_t i = 0; i < le16(coff + 2); i++, sec += 40) {
        uint32_t vsize = le32(sec + 8), va = le32(sec + 12), ch = le32(sec + 36);
        if (vsize == 0) vsize = le32(sec + 16);
        for (uint64_t a = va & ~(PAGE_SIZE - 1); a < (uint64_t)va + vsize && a < m->size; a += PAGE_SIZE) {
            uint64_t *f = &flags[a / PAGE_SIZE];
            if (ch & SCN_WRITE) *f |= VMM_WRITE;
            if (ch & SCN_EXECUTE) *f &= ~VMM_NO_EXEC;
        }
    }
    bool ok = true;
    for (uint32_t p = 0; p < pages && ok; p++) {
        uint64_t va = m->base + (uint64_t)p * PAGE_SIZE;
        if (vmm_lookup_in(l->space, va, NULL) != 0) {
            kprintf("PE: %s choca con otra parte del programa\n", m->name);
            ok = false;
            break;
        }
        uint64_t phys = pmm_alloc_page();
        if (phys == 0) {
            ok = false;
            break;
        }
        memcpy(phys_to_virt(phys), m->img + (uint64_t)p * PAGE_SIZE, PAGE_SIZE);
        vmm_map_in(l->space, va, phys, flags[p]);
    }
    kfree(flags);
    return ok;
}

bool pe_load(uint64_t space, const void *data, size_t size, uint64_t *entry, uint64_t *image_base) {
    struct loader *l = kzalloc(sizeof(*l));
    if (l == NULL) return false;
    l->space = space;
    l->next_dll_base = DLL_AREA;
    struct module *exe = &l->mods[l->count++];
    copy_name(exe->name, "el programa", sizeof(exe->name));
    bool ok = build_image(exe, data, size, false);
    if (ok) {
        uint64_t preferred = le64(opt(exe) + 24);
        bool fits = preferred >= 0x10000 && preferred < DLL_AREA && exe->size <= DLL_AREA - preferred;
        exe->base = fits ? preferred : 0x0000000140000000ULL;
        uint16_t subsystem = le16(opt(exe) + 68);
        if (subsystem != 3 && subsystem != 2) {
            kprintf("PE: subsistema %u no soportado (solo consola y ventanas)\n", subsystem);
            ok = false;
        }
        ok = ok && relocate(exe) && resolve_imports(l, 0);
    }
    for (int i = 0; ok && i < l->count; i++) {
        ok = map_module(l, &l->mods[i]);
    }
    if (ok) {
        uint32_t ep = le32(opt(&l->mods[0]) + 16);
        ok = ep != 0 && ep < l->mods[0].size;
        *entry = l->mods[0].base + ep;
        *image_base = l->mods[0].base;
    }
    for (int i = 0; i < l->count; i++) {
        kfree(l->mods[i].img);
    }
    kfree(l);
    return ok;
}
