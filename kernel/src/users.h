/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Usuarios de MONE: nombres, contraseñas y quién puede tocar qué carpeta. */
#ifndef MONE_USERS_H
#define MONE_USERS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define USER_NAME_MAX 24   /* Con el '\0'. */
#define USER_PASS_MAX 64

/* Quién hace algo: un usuario, o el propio kernel (sistema). */
struct identity {
    char name[USER_NAME_MAX]; /* "" = nadie conectado todavía. */
    bool admin;
};

/* Carga los usuarios del disco (/configuracion/usuarios.txt). Después de vfs_init. */
void users_init(void);

/* Pide iniciar sesión en la consola (o crear el primer usuario) y no vuelve
 * hasta que alguien entra. */
void users_console_login(void);

/* Cierra la sesión de la consola. */
void users_logout(void);

/* Identidad de quien hace la operación actual: el programa que llama, o la
 * persona conectada a la consola si es el kernel. */
const struct identity *users_current(void);

/* Identidad de la consola (la heredan los programas que se abren desde ella). */
const struct identity *users_console(void);

/* El kernel lee o escribe sus propios archivos protegidos (la lista de
 * usuarios): mientras dure, el hilo actual puede todo. */
void users_system_begin(void);
void users_system_end(void);
bool users_system_active(void);

/* Comandos de la consola. */
/* Lee una línea de la consola. secret: muestra '*' en lugar de las letras. */
void users_read_line(char *buf, size_t size, bool secret);

void users_cmd_list(void);
void users_cmd_add(char *args);
void users_cmd_remove(char *args);
void users_cmd_password(void);
void users_cmd_whoami(void);

/* Carpeta personal del usuario ("/usuarios/<nombre>"). */
void users_home(const char *name, char *out, int size);

/* Lo usa la prueba automática: ¿hay disco para guardar usuarios? */
bool users_have_storage(void);

#endif
