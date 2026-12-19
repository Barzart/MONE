/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Cargador de programas de Windows (formato PE: .exe y .dll de 64 bits). */
#ifndef MONE_PE_H
#define MONE_PE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Carpeta donde se buscan las DLL del sistema (ntdll.dll, kernel32.dll...). */
#define PE_SYSTEM_DIR "/sistema/"

/* ¿Empieza como un ejecutable de Windows ("MZ")? */
bool pe_is_pe(const void *data, size_t size);

/* Carga el .exe y las DLL que necesita en el espacio de memoria dado,
 * con reubicaciones e importaciones resueltas. Devuelve la dirección de
 * entrada y la base del .exe. Si falla, escribe el motivo en consola. */
bool pe_load(uint64_t space, const void *data, size_t size, uint64_t *entry, uint64_t *image_base);

#endif
