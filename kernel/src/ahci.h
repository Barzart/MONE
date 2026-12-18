/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Controlador de discos SATA (AHCI). */
#ifndef MONE_AHCI_H
#define MONE_AHCI_H

/* Busca controladores AHCI en el bus PCI y registra sus discos.
 * Devuelve el número de discos encontrados. */
int ahci_init(void);

#endif
