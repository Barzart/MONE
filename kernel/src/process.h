/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Procesos: un programa en modo usuario con su propio espacio de memoria. */
#ifndef MONE_PROCESS_H
#define MONE_PROCESS_H

#include <stddef.h>
#include <stdint.h>

enum process_state {
    PROCESS_RUNNING,
    PROCESS_EXITED,
};

struct thread;
struct vfs_file;

#define PROCESS_MAX_FILES 16

struct process {
    int pid;
    char name[32];
    uint64_t space;      /* Tabla principal de páginas del proceso. */
    uint64_t entry;
    uint64_t user_stack_top;
    uint64_t user_rsp;   /* Pila al entrar por primera vez en modo usuario. */
    uint64_t entry_arg;  /* Valor de rcx al entrar (programas de Windows: el PEB). */
    uint64_t gs_base;    /* Programas de Windows: dirección del TEB (gs:0). */
    enum process_state state;
    int exit_code;
    struct thread *thread;
    struct vfs_file *files[PROCESS_MAX_FILES]; /* Archivos abiertos. */
    struct process *next;
};

/* Carga un programa ELF y lo pone en marcha. Devuelve NULL si falla. */
struct process *process_spawn(const char *name, const void *elf, size_t size);

/* Termina el proceso actual con el código dado. */
__attribute__((noreturn)) void process_exit(int code);

/* Espera (durmiendo) a que el proceso termine y devuelve su código de salida. */
int process_wait(struct process *p);

uint64_t process_space(struct process *p);
struct process *process_current(void);
struct process *process_list(void);

/* Lo llama el planificador al liberar el hilo: libera la memoria del proceso. */
void process_release(struct process *p);

#endif
