/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stddef.h>
#include <stdint.h>
#include "programs.h"

/* Los símbolos los define build/gen/programs.S, que incrusta los .elf. */
#define PROGRAM(name, description) \
    extern const uint8_t program_##name##_start[], program_##name##_end[];
#include "programs.def"
#undef PROGRAM

#define PROGRAM(name, description) \
    { #name, description, program_##name##_start, program_##name##_end },
const struct program programs[] = {
#include "programs.def"
};
#undef PROGRAM

const size_t program_count = sizeof(programs) / sizeof(programs[0]);

static int str_eq(const char *a, const char *b) {
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

const struct program *program_find(const char *name) {
    for (size_t i = 0; i < program_count; i++) {
        if (str_eq(programs[i].name, name)) {
            return &programs[i];
        }
    }
    return NULL;
}
