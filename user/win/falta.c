/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Usa una función de kernel32 que no existe: MONE debe explicar qué falta
 * con un mensaje claro, sin fallar. */
#include <windows.h>

__declspec(dllimport) void WINAPI FuncionQueNoExiste(void);

void __cdecl inicio(void) {
    FuncionQueNoExiste();
    ExitProcess(0);
}
