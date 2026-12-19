/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* .exe sin ninguna DLL: el punto de entrada simplemente devuelve un número.
 * Prueba el cargador sin importaciones y la salida al volver de la entrada. */
int __cdecl inicio(void) {
    volatile int x = 40;
    return x + 2;
}
