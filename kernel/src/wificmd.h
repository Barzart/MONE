/* SPDX-License-Identifier: GPL-2.0-or-later */
/* El comando "wifi" y las redes guardadas: MONE se vuelve a conectar solo a
 * una red guardada cuando la oye (como en otros sistemas). */
#ifndef MONE_WIFICMD_H
#define MONE_WIFICMD_H

/* Carga las redes guardadas y arranca el hilo que se conecta solo.
 * Después de users_init. */
void wifi_saved_init(void);

/* wifi [buscar | conectar <red> | desconectar | guardadas | olvidar <red>] */
void wifi_cmd(char *args);

#endif
