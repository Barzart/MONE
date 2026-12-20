/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Imágenes PE (.exe y .dll de 64 bits).
 *
 * El kernel solo arma la imagen de un archivo en memoria: copia cabeceras y
 * secciones a su sitio y aplica las reubicaciones si no puede ir en su
 * dirección preferida, como hace el kernel de Windows al proyectar una
 * sección SEC_IMAGE. Resolver importaciones y llamar a DllMain es trabajo de
 * ntdll, en modo usuario. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "console.h"
#include "heap.h"
#include "nt.h"
#include "pe.h"
#include "pmm.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

#define MAX_IMAGE_SIZE   (512u * 1024 * 1024)

#define DIR_EXPORT 0
#define DIR_RELOC  5
#define DIR_COM    14

#define SCN_CODE    0x00000020u
#define SCN_EXECUTE 0x20000000u
#define SCN_READ    0x40000000u
#define SCN_WRITE   0x80000000u

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t le64(const uint8_t *p) { return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32); }
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static void put64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}

bool pe_is_pe(const void *data, size_t size) {
    const uint8_t *b = data;
    return size >= 0x40 && b[0] == 'M' && b[1] == 'Z';
}

/* Cabeceras de un archivo PE de 64 bits, ya comprobadas. */
struct pe_headers {
    uint32_t pe;            /* Desplazamiento de "PE\0\0". */
    const uint8_t *coff;
    const uint8_t *opt;     /* Cabecera opcional. */
    uint16_t nsections;
    const uint8_t *sections;
    uint32_t size_of_image;
    uint32_t size_of_headers;
};

static bool parse(const uint8_t *file, size_t size, struct pe_headers *h) {
    if (!pe_is_pe(file, size)) return false;
    uint32_t pe = le32(file + 0x3c);
    if (pe > size || size - pe < 24 + 112 || le32(file + pe) != 0x00004550 /* "PE\0\0" */) {
        return false;
    }
    const uint8_t *coff = file + pe + 4;
    uint16_t machine = le16(coff), nsections = le16(coff + 2), opt_size = le16(coff + 16);
    const uint8_t *o = coff + 20;
    if (machine != 0x8664 || le16(o) != 0x20b /* PE32+ */ || opt_size < 112 + 16 * 8
        || pe + 24 + (size_t)opt_size + nsections * 40u > size) {
        return false;
    }
    h->pe = pe;
    h->coff = coff;
    h->opt = o;
    h->nsections = nsections;
    h->sections = o + opt_size;
    h->size_of_image = le32(o + 56);
    h->size_of_headers = le32(o + 60);
    if (h->size_of_image == 0 || h->size_of_image > MAX_IMAGE_SIZE || h->size_of_headers > size
        || h->size_of_headers > h->size_of_image) {
        return false;
    }
    return true;
}

static uint32_t dir_rva(const uint8_t *opt, int i) { return le32(opt + 112 + i * 8); }
static uint32_t dir_size(const uint8_t *opt, int i) { return le32(opt + 116 + i * 8); }

bool pe_image_info(const uint8_t *file, size_t size, uint8_t out[0x40]) {
    struct pe_headers h;
    if (!parse(file, size, &h)) return false;
    memset(out, 0, 0x40);
    const uint8_t *o = h.opt;
    uint32_t entry = le32(o + 16);
    put64(out + 0x00, entry != 0 ? le64(o + 24) + entry : 0);   /* TransferAddress */
    put64(out + 0x10, le64(o + 72));                            /* MaximumStackSize */
    put64(out + 0x18, le64(o + 80));                            /* CommittedStackSize */
    put32(out + 0x20, le16(o + 68));                            /* SubSystemType */
    put16(out + 0x24, le16(o + 50));                            /* MinorSubsystemVersion */
    put16(out + 0x26, le16(o + 48));                            /* MajorSubsystemVersion */
    put16(out + 0x28, le16(o + 40));                            /* MajorOperatingSystemVersion */
    put16(out + 0x2a, le16(o + 42));                            /* MinorOperatingSystemVersion */
    put16(out + 0x2c, le16(h.coff + 18));                       /* ImageCharacteristics */
    put16(out + 0x2e, le16(o + 70));                            /* DllCharacteristics */
    put16(out + 0x30, le16(h.coff));                            /* Machine */
    bool code = le32(o + 4) != 0;
    for (uint16_t i = 0; i < h.nsections; i++) {
        if (le32(h.sections + i * 40 + 36) & (SCN_CODE | SCN_EXECUTE)) code = true;
    }
    out[0x32] = code ? 1 : 0;                                   /* ImageContainsCode */
    uint8_t flags = 0;
    if (dir_rva(o, DIR_COM) != 0) flags |= 0x01;                /* ComPlusNativeReady (aprox.) */
    out[0x33] = flags;
    put32(out + 0x34, le32(o + 100));                           /* LoaderFlags */
    put32(out + 0x38, (uint32_t)size);                          /* ImageFileSize */
    put32(out + 0x3c, le32(o + 64));                            /* CheckSum */
    return true;
}

bool pe_image_flags(const uint8_t *file, size_t size, uint16_t *characteristics, uint16_t *dll_characteristics) {
    struct pe_headers h;
    if (!parse(file, size, &h)) return false;
    *characteristics = le16(h.coff + 18);
    *dll_characteristics = le16(h.opt + 70);
    return true;
}

bool pe_has_relocations(const uint8_t *file, size_t size) {
    struct pe_headers h;
    return parse(file, size, &h) && dir_rva(h.opt, DIR_RELOC) != 0 && dir_size(h.opt, DIR_RELOC) != 0;
}

uint64_t pe_preferred_base(const uint8_t *file, size_t size) {
    struct pe_headers h;
    return parse(file, size, &h) ? le64(h.opt + 24) : 0;
}

uint32_t pe_image_size(const uint8_t *file, size_t size) {
    struct pe_headers h;
    return parse(file, size, &h) ? (h.size_of_image + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1) : 0;
}

/* ¿Cabe [rva, rva+len) en una imagen de img_size bytes? */
static bool in_image(uint32_t img_size, uint64_t rva, uint64_t len) {
    return rva <= img_size && len <= img_size - rva;
}

/* Aplica las reubicaciones para mover la imagen de su base preferida a base. */
static bool relocate(uint8_t *img, uint32_t img_size, const uint8_t *opt, uint16_t characteristics,
                     uint64_t base) {
    uint64_t delta = base - le64(opt + 24);
    if (delta == 0) return true;
    if (characteristics & 0x0001) return false; /* Reubicaciones quitadas al enlazar. */
    uint32_t rva = dir_rva(opt, DIR_RELOC), size = dir_size(opt, DIR_RELOC);
    if (rva == 0 || size == 0) return true;
    if (!in_image(img_size, rva, size)) return false;
    uint32_t pos = 0;
    while (pos + 8 <= size) {
        const uint8_t *block = img + rva + pos;
        uint32_t page = le32(block), block_size = le32(block + 4);
        if (block_size < 8 || pos + block_size > size) return false;
        for (uint32_t i = 8; i + 2 <= block_size; i += 2) {
            uint16_t entry = le16(block + i);
            uint32_t type = entry >> 12, target = page + (entry & 0xfff);
            if (type == 0) continue;                 /* Relleno. */
            if (type == 10) {                        /* DIR64 */
                if (!in_image(img_size, target, 8)) return false;
                put64(img + target, le64(img + target) + delta);
            } else if (type == 3) {                  /* HIGHLOW (32 bits) */
                if (!in_image(img_size, target, 4)) return false;
                put32(img + target, le32(img + target) + (uint32_t)delta);
            } else {
                return false;
            }
        }
        pos += block_size;
    }
    return true;
}

static uint32_t section_prot(uint32_t ch) {
    bool x = (ch & SCN_EXECUTE) != 0, w = (ch & SCN_WRITE) != 0;
    if (x && w) return PAGE_EXECUTE_WRITECOPY;
    if (x) return PAGE_EXECUTE_READ;
    if (w) return PAGE_WRITECOPY;
    return PAGE_READONLY;
}

uint8_t *pe_build(const uint8_t *file, size_t size, uint64_t base, uint32_t *img_size, uint32_t *prots) {
    struct pe_headers h;
    if (!parse(file, size, &h)) return NULL;
    uint32_t isize = (h.size_of_image + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    uint8_t *img = kzalloc(isize);
    if (img == NULL) return NULL;
    memcpy(img, file, h.size_of_headers);
    for (uint32_t p = 0; p < isize / PAGE_SIZE; p++) prots[p] = PAGE_READONLY;
    for (uint16_t i = 0; i < h.nsections; i++) {
        const uint8_t *sec = h.sections + i * 40;
        uint32_t vsize = le32(sec + 8), va = le32(sec + 12), raw_size = le32(sec + 16), raw_ptr = le32(sec + 20);
        uint32_t copy = raw_size < vsize || vsize == 0 ? raw_size : vsize;
        if (vsize == 0) vsize = raw_size;
        if (copy != 0) {
            if (raw_ptr > size || copy > size - raw_ptr || !in_image(isize, va, copy)) {
                kfree(img);
                return NULL;
            }
            memcpy(img + va, file + raw_ptr, copy);
        }
        uint32_t prot = section_prot(le32(sec + 36));
        for (uint64_t a = va & ~(PAGE_SIZE - 1); a < (uint64_t)va + vsize && a < isize; a += PAGE_SIZE) {
            prots[a / PAGE_SIZE] = prot;
        }
    }
    const uint8_t *opt_img = img + h.pe + 24;
    if (!relocate(img, isize, opt_img, le16(h.coff + 18), base)) {
        kfree(img);
        return NULL;
    }
    /* La cabecera en memoria dice dónde quedó la imagen (como en Windows):
     * así ntdll no intenta reubicarla otra vez. */
    put64(img + h.pe + 24 + 24, base);
    *img_size = isize;
    return img;
}

uint32_t pe_export_rva(const uint8_t *file, size_t size, const char *name) {
    /* Se busca en el archivo: hay que pasar de RVA a posición en el archivo. */
    struct pe_headers h;
    if (!parse(file, size, &h)) return 0;
    uint32_t ex_rva = dir_rva(h.opt, DIR_EXPORT);
    if (ex_rva == 0) return 0;
#define FILE_POS(rva, out) do { \
        out = (uint64_t)-1; \
        for (uint16_t s_ = 0; s_ < h.nsections; s_++) { \
            const uint8_t *sec_ = h.sections + s_ * 40; \
            uint32_t va_ = le32(sec_ + 12), raw_ = le32(sec_ + 16), ptr_ = le32(sec_ + 20); \
            if ((rva) >= va_ && (rva) < va_ + raw_) { out = (uint64_t)ptr_ + ((rva) - va_); break; } \
        } \
    } while (0)
    uint64_t ex;
    FILE_POS(ex_rva, ex);
    if (ex == (uint64_t)-1 || ex + 40 > size) return 0;
    uint32_t nnames = le32(file + ex + 24);
    uint32_t funcs = le32(file + ex + 28), names = le32(file + ex + 32), ords = le32(file + ex + 36);
    uint64_t fpos, npos, opos;
    FILE_POS(funcs, fpos);
    FILE_POS(names, npos);
    FILE_POS(ords, opos);
    if (fpos == (uint64_t)-1 || npos == (uint64_t)-1 || opos == (uint64_t)-1) return 0;
    for (uint32_t i = 0; i < nnames; i++) {
        if (npos + i * 4 + 4 > size || opos + i * 2 + 2 > size) return 0;
        uint64_t spos;
        FILE_POS(le32(file + npos + i * 4), spos);
        if (spos == (uint64_t)-1) continue;
        size_t k = 0;
        while (spos + k < size && name[k] != '\0' && file[spos + k] == (uint8_t)name[k]) k++;
        if (name[k] == '\0' && spos + k < size && file[spos + k] == 0) {
            uint16_t index = le16(file + opos + i * 2);
            if (fpos + index * 4u + 4 > size) return 0;
            return le32(file + fpos + index * 4u);
        }
    }
#undef FILE_POS
    return 0;
}
