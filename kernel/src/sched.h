/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Hilos del kernel y planificador por turnos con expropiación. */
#ifndef MONE_SCHED_H
#define MONE_SCHED_H

#include <stdbool.h>
#include <stdint.h>

enum thread_state {
    THREAD_READY,
    THREAD_RUNNING,
    THREAD_SLEEPING,
    THREAD_DEAD,
    THREAD_SUSPENDED,  /* No corre hasta que alguien lo despierte (thread_wake). */
};

struct process;
struct ntobj;

struct thread {
    uint64_t rsp;          /* Pila del kernel guardada al cambiar de hilo. */
    void *kstack;          /* Memoria de la pila del kernel (NULL en el hilo de arranque). */
    uint64_t kstack_top;
    int id;
    enum thread_state state;
    char name[32];
    uint64_t wake_tick;
    struct process *process; /* NULL si es un hilo del kernel. */
    uint8_t *fpu;            /* Registros x87/SSE guardados (512 bytes, alineados a 16). */
    uint64_t gs_base;        /* Programas de Windows: el TEB del hilo (gs:0). */
    struct ntobj *ntobj;     /* Programas de Windows: el objeto "hilo" (ver nt.h). */
    volatile bool nt_alerted; /* NtAlertThreadByThreadId pendiente. */
    volatile bool nt_wake_pending; /* Algo cambió mientras miraba si esperar (ntsync.c). */
    int nt_in_exception;      /* Excepciones entregadas sin NtContinue (evita bucles). */
    /* Hilos de programas: dónde entra en modo usuario la primera vez. */
    uint64_t user_rip, user_rsp, user_arg;
    volatile bool kill_pending;      /* Debe terminar antes de volver al programa. */
    int kill_code;                   /* Con qué código (si no termina el proceso entero). */
    volatile uint32_t suspend_count; /* > 0: se detiene antes de volver al programa. */
    void *fpu_alloc;
    int fs_system;           /* > 0: el kernel usa sus archivos protegidos (users.c). */
    const char *spawn_isolate_dir; /* No NULL: el próximo proceso que cree este hilo es una app aislada. */
    struct thread *next;     /* Lista de todos los hilos. */
};

/* Datos por procesador que usa la entrada de las llamadas al sistema (vía GS). */
struct cpu_local {
    uint64_t kernel_stack; /* %gs:0 */
    uint64_t user_stack;   /* %gs:8 */
};

typedef void (*thread_entry)(void *arg);

/* Convierte el flujo de arranque en el primer hilo y crea el hilo ocioso. */
void sched_init(void);

struct thread *thread_create(const char *name, thread_entry entry, void *arg, struct process *process);
/* Igual, pero el hilo queda en THREAD_SUSPENDED hasta thread_wake. */
struct thread *thread_create_suspended(const char *name, thread_entry entry, void *arg, struct process *process);
/* Pasa a listo un hilo dormido o suspendido (no hace nada con los demás). */
void thread_wake(struct thread *t);
/* El hilo actual queda suspendido hasta que otro lo despierte. */
void thread_suspend_self(void);
struct thread *thread_current(void);

/* Cede el procesador a otro hilo listo. */
void thread_yield(void);
void thread_sleep_ms(uint64_t ms);
/* Duerme como mucho ms, salvo que *a o *b ya estén en true (se mira con las
 * interrupciones desactivadas: un aviso que llega justo antes no se pierde). */
void thread_sleep_unless(uint64_t ms, volatile bool *a, volatile bool *b);
__attribute__((noreturn)) void thread_exit(void);

/* Lo llama el temporizador en cada pulso: despierta hilos y reparte turnos. */
void sched_tick(uint64_t now);

/* Recorre los hilos. Entre sched_lock y sched_unlock la lista no cambia
 * (ningún hilo terminado se libera mientras se recorre). */
struct thread *sched_threads(void);
uint64_t sched_lock(void);
void sched_unlock(uint64_t flags);

/* Cambios de contexto realizados desde el arranque. */
uint64_t sched_switches(void);

#endif
