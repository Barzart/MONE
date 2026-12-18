/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Programas incluidos dentro del kernel mientras no haya sistema de archivos. */
#ifndef MONE_PROGRAMS_H
#define MONE_PROGRAMS_H

#include <stddef.h>
#include <stdint.h>

struct program {
    const char *name;
    const char *description;
    const uint8_t *start;
    const uint8_t *end;
};

extern const struct program programs[];
extern const size_t program_count;

const struct program *program_find(const char *name);

#endif
