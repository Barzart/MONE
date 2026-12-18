/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Cuenta del 1 al 5 durmiendo entre números. Si se lanzan varios a la vez,
 * sus mensajes se intercalan: el planificador reparte el procesador. */
#include "lib/mone.h"

int main(void) {
    int pid = mone_getpid();
    for (int i = 1; i <= 5; i++) {
        mone_print("[contador ");
        mone_print_number(pid);
        mone_print("] ");
        mone_print_number(i);
        mone_print("\n");
        mone_sleep(100 + (uint64_t)pid * 20);
    }
    return pid;
}
