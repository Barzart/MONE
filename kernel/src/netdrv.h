/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Controladores de tarjetas de red. Cada uno busca sus tarjetas en el bus
 * PCI, las prepara y las registra con net_register. Devuelven cuántas. */
#ifndef MONE_NETDRV_H
#define MONE_NETDRV_H

#include <stdint.h>

int e1000_init(void);       /* Intel PRO/1000 (e1000, e1000e) */
int virtio_net_init(void);  /* virtio-net 1.x (QEMU/KVM, nubes) */
int rtl8139_init(void);     /* Realtek RTL8139 */
int rtl8168_init(void);     /* Realtek RTL8111/8168, 8169, 8101 */

/* MAC al azar "administrada localmente", para tarjetas sin una válida. */
void netdrv_random_mac(uint8_t mac[6]);

#endif
