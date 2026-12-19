/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Controlador de discos NVMe (unidades SSD M.2 y PCIe). */
#ifndef MONE_NVME_H
#define MONE_NVME_H

/* Busca controladores NVMe en el bus PCI y registra sus discos.
 * Devuelve el número de discos (espacios de nombres) encontrados. */
int nvme_init(void);

#endif
