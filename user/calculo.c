/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Trabaja sin dormir ni ceder el turno: sirve para comprobar que el
 * planificador le quita el procesador y los demás siguen avanzando. */
#include "lib/mone.h"

int main(void) {
    uint64_t start = mone_uptime();
    volatile uint64_t x = 0;
    while (mone_uptime() - start < 300) {
        for (int i = 0; i < 100000; i++) {
            x += (uint64_t)i;
        }
    }
    mone_print("[calculo] termine 300 ms de trabajo continuo\n");
    return 0;
}
