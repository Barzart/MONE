/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Imágenes de Windows (formato PE: .exe y .dll de 64 bits). */
#ifndef MONE_PE_H
#define MONE_PE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Carpeta de las DLL del sistema (ntdll.dll, kernel32.dll...): en los
 * programas de Windows es C:\windows\system32. */
#define PE_SYSTEM_DIR "/sistema/"

/* ¿Empieza como un ejecutable de Windows ("MZ")? */
bool pe_is_pe(const void *data, size_t size);

/* Base preferida y tamaño en memoria (en páginas enteras); 0 si no es un PE
 * de 64 bits válido. */
/* Characteristics y DllCharacteristics de la cabecera. */
bool pe_image_flags(const uint8_t *file, size_t size, uint16_t *characteristics, uint16_t *dll_characteristics);
/* ¿Tiene tabla de reubicaciones (se puede cargar en otra base)? */
bool pe_has_relocations(const uint8_t *file, size_t size);
uint64_t pe_preferred_base(const uint8_t *file, size_t size);
uint32_t pe_image_size(const uint8_t *file, size_t size);

/* Arma la imagen para la dirección base, en memoria del kernel (kfree al
 * terminar). prots recibe la protección PAGE_* de cada página. */
uint8_t *pe_build(const uint8_t *file, size_t size, uint64_t base, uint32_t *img_size, uint32_t *prots);

#endif
