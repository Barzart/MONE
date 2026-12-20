/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Tarjetas de red Intel PRO/1000 (e1000) y 82574/82583 (e1000e). */
#ifndef MONE_E1000_H
#define MONE_E1000_H

/* Busca las tarjetas en el bus PCI y las registra en la red. Devuelve cuántas. */
int e1000_init(void);

#endif
