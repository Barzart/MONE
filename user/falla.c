/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Intenta escribir en la memoria del kernel. MONE debe detener solo este
 * programa y seguir funcionando. */
#include "lib/mone.h"

int main(void) {
    mone_print("[falla] voy a escribir en la memoria del kernel...\n");
    *(volatile uint64_t *)0xffffffff80000000ULL = 0;
    mone_print("[falla] ERROR: la escritura no fue bloqueada\n");
    return 1;
}
