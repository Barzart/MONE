/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Procesos: un programa en modo usuario con su propio espacio de memoria. */
#ifndef MONE_PROCESS_H
#define MONE_PROCESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "users.h"

enum process_state {
    PROCESS_RUNNING,
    PROCESS_EXITED,
};

struct thread;
struct vfs_file;
struct ntobj;
struct uvm_region;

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
    uint32_t cookie;            /* ProcessCookie (aleatorio, 0 = sin elegir). */
    /* Direcciones al azar (ASLR), elegidas al crear el proceso: cuánto se
     * corren la pila de los programas de MONE y el primer hueco libre de
     * memoria de los de Windows. Los .exe y .dll van a una base al azar
     * cada vez (ntmem.c). */
    uint64_t aslr_stack;
    uint64_t aslr_bottom;
    /* Usuario dueño del programa: el de quien lo abrió (otro programa o la
     * consola). Decide qué carpetas puede tocar (vfs.c). */
    struct identity user;
    /* App aislada: solo lee /sistema y app_dir (su carpeta), y solo escribe
     * en la carpeta de su usuario y en /temp (vfs_access). Sus hijos también
     * quedan aislados. */
    bool isolated;
    char app_dir[96];
    /* Sin red porque su padre la tenía bloqueada en el cortafuegos (firewall.c). */
    bool net_blocked;
    struct thread *thread;
    struct vfs_file *files[PROCESS_MAX_FILES]; /* Archivos abiertos. */
    struct ksock *sockets[32];  /* Conexiones de red (netsock.c, MNET_MAX_SOCKETS). */
    /* Programas de Windows (ver nt.h). */
    bool windows;
    struct ntobj **handles;     /* Tabla de handles; el handle h es handles[h / 4 - 1]. */
    uint32_t handle_count;
    struct uvm_region *regions; /* Memoria virtual reservada, ordenada por dirección. */
    uint64_t peb;
    uint64_t image_base;
    uint64_t ntdll_base;
    struct ntobj *self;         /* El objeto "proceso" que ven los handles. */
    uint8_t image_info[0x40];   /* SECTION_IMAGE_INFORMATION del .exe. */
    uint32_t nt_exit_status;
    uint64_t nt_thread_entry;   /* LdrInitializeThunk: donde empiezan los hilos nuevos. */
    uint64_t nt_user_start;     /* RtlUserThreadStart. */
    int live_threads;           /* Hilos que todavía no terminaron. */
    int thread_refs;            /* Hilos cuya memoria del kernel aún no se liberó. */
    bool terminating;           /* Alguien pidió terminar el proceso entero. */
    struct thread *volatile nt_owner; /* Hilo que atiende ahora una llamada de Windows (ver nt.c). */
    struct process *next;
};

/* Crea un proceso vacío (con su espacio de memoria), aún sin hilo. */
struct process *process_create(const char *name);
/* Crea el hilo que entra en modo usuario en p->entry con rsp = p->user_rsp. */
bool process_start(struct process *p);
/* Crea otro hilo del proceso, suspendido: entrará en modo usuario en rip con
 * esa pila, rcx = arg y gs = gs_base cuando alguien lo despierte. */
struct thread *process_add_thread(struct process *p, uint64_t rip, uint64_t rsp, uint64_t arg, uint64_t gs_base);
/* Antes de volver a modo usuario: termina o detiene el hilo si se pidió. */
void process_user_return(void);
/* Termina solo el hilo actual; si era el último, termina el proceso. */
__attribute__((noreturn)) void process_thread_exit(int code);
/* Pide a los demás hilos del proceso actual que terminen. */
void process_kill_others(void);
/* Pide a todos los hilos de otro proceso que terminen, con ese código. */
void process_kill(struct process *p, int code);
/* Descarta un proceso que no llegó a arrancar. */
void process_abort(struct process *p);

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
