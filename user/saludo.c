/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Este programa no va dentro del kernel: solo existe en el disco de prueba. */
#include "lib/mone.h"

int main(void) {
    mone_print("Este programa se cargó desde el disco. Proceso ");
    mone_print_number(mone_getpid());
    mone_print(".\n");
    return 7;
}
