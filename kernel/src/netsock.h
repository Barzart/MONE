/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Sockets de los programas de Windows (llamadas MNET_*, ver monenet.h). */
#ifndef MONE_NETSOCK_H
#define MONE_NETSOCK_H

#include <stdint.h>
#include "nt.h"

struct process;

ntstatus net_socket_call(uint32_t code, uint64_t args);
/* Cierra las conexiones de un programa que termina. */
void net_sockets_cleanup(struct process *p);

#endif
