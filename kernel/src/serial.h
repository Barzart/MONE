/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MONE_SERIAL_H
#define MONE_SERIAL_H

/* Puerto serie COM1: salida de diagnóstico que leen QEMU y las pruebas. */
void serial_init(void);
void serial_putc(char c);
void serial_write(const char *s);

#endif
