/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Usa una función de kernel32 que MONE todavía no tiene (Beep): el cargador
 * debe negarse a ejecutarlo con un mensaje claro, sin fallar. */
#include <windows.h>

void __cdecl inicio(void) {
    Beep(440, 100);
    ExitProcess(0);
}
