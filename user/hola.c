/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Saluda y termina. */
#include "lib/mone.h"

int main(void) {
    mone_print("Hola desde un programa en modo usuario. Soy el proceso ");
    mone_print_number(mone_getpid());
    mone_print(".\n");
    return 0;
}
