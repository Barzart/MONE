/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stddef.h>
#include <stdint.h>
#include "console.h"
#include "cpu.h"
#include "gdt.h"
#include "heap.h"
#include "process.h"
#include "sched.h"
#include "timer.h"
#include "vmm.h"

#define KERNEL_STACK_SIZE (32 * 1024)

void switch_context(uint64_t *old_rsp, uint64_t new_rsp);
void thread_start(void);

struct cpu_local cpu_local;

static struct thread boot_thread;
static struct thread *idle_thread;
static struct thread *current;
static struct thread *all_threads;
static int next_id;
static uint64_t switches;
static volatile uint64_t ticks_now;

static inline uint64_t irq_save(void) {
    uint64_t flags;
    __asm__ volatile ("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static inline void irq_restore(uint64_t flags) {
    if (flags & 0x200) {
        __asm__ volatile ("sti" : : : "memory");
    }
}

static void copy_name(char *dst, const char *src) {
    size_t i = 0;
    for (; src[i] != '\0' && i < 31; i++) {
        dst[i] = src[i];
    }
    dst[i] = '\0';
}

/* Elige el siguiente hilo listo después del actual; el ocioso solo si no hay otro. */
static struct thread *pick_next(void) {
    struct thread *t = current->next != NULL ? current->next : all_threads;
    for (struct thread *start = t;;) {
        if (t != idle_thread && (t->state == THREAD_READY
         || (t == current && t->state == THREAD_RUNNING))) {
            return t;
        }
        t = t->next != NULL ? t->next : all_threads;
        if (t == start) {
            break;
        }
    }
    return idle_thread;
}

/* Estado inicial de los registros x87/SSE de un hilo nuevo (tras fninit). */
static uint8_t fpu_initial[512] __attribute__((aligned(16)));

/* Los programas usan SSE (los de Windows siempre: es parte de x86-64). El
 * kernel se compila sin SSE, así que basta con guardar y restaurar estos
 * registros al cambiar de hilo. */
static void fpu_init(void) {
    uint64_t cr0, cr4;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    cr0 &= ~(1ull << 2);  /* EM: sin emulación */
    cr0 |= (1ull << 1);   /* MP */
    cr0 &= ~(1ull << 3);  /* TS */
    cr0 |= (1ull << 16);  /* WP: el kernel también respeta las páginas de solo lectura
                           * de los programas al copiarles datos. */
    __asm__ volatile ("mov %0, %%cr0" : : "r"(cr0));
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1ull << 9) | (1ull << 10); /* OSFXSR, OSXMMEXCPT */
    __asm__ volatile ("mov %0, %%cr4" : : "r"(cr4));
    __asm__ volatile ("fninit");
    uint32_t mxcsr = 0x1f80; /* Todas las excepciones de coma flotante enmascaradas. */
    __asm__ volatile ("ldmxcsr %0" : : "m"(mxcsr));
    __asm__ volatile ("fxsave %0" : "=m"(fpu_initial));
}

static bool fpu_alloc(struct thread *t) {
    t->fpu_alloc = kmalloc(512 + 16);
    if (t->fpu_alloc == NULL) return false;
    t->fpu = (uint8_t *)(((uint64_t)t->fpu_alloc + 15) & ~15ull);
    for (int i = 0; i < 512; i++) t->fpu[i] = fpu_initial[i];
    return true;
}

static void schedule(void) {
    uint64_t flags = irq_save();
    struct thread *next = pick_next();
    if (next != current) {
        struct thread *prev = current;
        if (prev->state == THREAD_RUNNING) {
            prev->state = THREAD_READY;
        }
        next->state = THREAD_RUNNING;
        current = next;
        switches++;
        if (next->kstack_top != 0) {
            gdt_set_kernel_stack(next->kstack_top);
            cpu_local.kernel_stack = next->kstack_top;
        }
        if (prev->fpu != NULL) __asm__ volatile ("fxsave (%0)" : : "r"(prev->fpu) : "memory");
        if (next->fpu != NULL) __asm__ volatile ("fxrstor (%0)" : : "r"(next->fpu) : "memory");
        vmm_switch_space(next->process != NULL ? process_space(next->process) : vmm_kernel_space());
        /* GS del programa: los de Windows tienen ahí su TEB. */
        wrmsr(0xc0000101, next->gs_base); /* IA32_GS_BASE */
        switch_context(&prev->rsp, next->rsp);
    }
    irq_restore(flags);
}

/* Libera la memoria de los hilos terminados. Corre en el hilo ocioso, que
 * nunca es uno de ellos, así que ninguna pila se libera mientras se usa. */
static void reap(void) {
    uint64_t flags = irq_save();
    struct thread **link = &all_threads;
    while (*link != NULL) {
        struct thread *t = *link;
        if (t->state == THREAD_DEAD && t != current) {
            *link = t->next;
            irq_restore(flags);
            if (t->process != NULL) {
                process_release(t->process);
            }
            kfree(t->kstack);
            kfree(t->fpu_alloc);
            kfree(t);
            flags = irq_save();
            link = &all_threads;
            continue;
        }
        link = &t->next;
    }
    irq_restore(flags);
}

static void idle_loop(void *arg) {
    (void)arg;
    for (;;) {
        reap();
        __asm__ volatile ("sti; hlt");
    }
}

void sched_init(void) {
    fpu_init();
    copy_name(boot_thread.name, "consola");
    boot_thread.id = next_id++;
    boot_thread.state = THREAD_RUNNING;
    current = &boot_thread;
    all_threads = &boot_thread;

    /* GS del kernel: la entrada de las llamadas al sistema lo usa para encontrar su pila. */
    wrmsr(0xc0000102, (uint64_t)&cpu_local); /* IA32_KERNEL_GS_BASE */
    wrmsr(0xc0000101, 0);                    /* IA32_GS_BASE */

    idle_thread = thread_create("ocioso", idle_loop, NULL, NULL);
}

static struct thread *create(const char *name, thread_entry entry, void *arg, struct process *process,
                             enum thread_state initial) {
    struct thread *t = kzalloc(sizeof(*t));
    void *stack = kmalloc(KERNEL_STACK_SIZE);
    if (t == NULL || stack == NULL) {
        kfree(t);
        kfree(stack);
        return NULL;
    }
    if (process != NULL && !fpu_alloc(t)) {
        kfree(t);
        kfree(stack);
        return NULL;
    }
    copy_name(t->name, name);
    t->kstack = stack;
    t->kstack_top = ((uint64_t)stack + KERNEL_STACK_SIZE) & ~0xfULL;
    t->process = process;
    t->gs_base = process != NULL ? process->gs_base : 0;

    /* Pila inicial con la forma que espera switch_context: seis registros
     * (r15, r14, r13, r12, rbp, rbx) y la dirección de retorno. */
    uint64_t *sp = (uint64_t *)t->kstack_top;
    *--sp = 0;                       /* Relleno para alinear a 16 bytes. */
    *--sp = (uint64_t)thread_start;  /* ret */
    *--sp = 0;                       /* rbx */
    *--sp = 0;                       /* rbp */
    *--sp = (uint64_t)entry;         /* r12 */
    *--sp = (uint64_t)arg;           /* r13 */
    *--sp = 0;                       /* r14 */
    *--sp = 0;                       /* r15 */
    t->rsp = (uint64_t)sp;

    uint64_t flags = irq_save();
    t->id = next_id++;
    t->state = initial;
    struct thread **link = &all_threads;
    while (*link != NULL) {
        link = &(*link)->next;
    }
    *link = t;
    irq_restore(flags);
    return t;
}

struct thread *thread_create(const char *name, thread_entry entry, void *arg, struct process *process) {
    return create(name, entry, arg, process, THREAD_READY);
}

struct thread *thread_create_suspended(const char *name, thread_entry entry, void *arg, struct process *process) {
    return create(name, entry, arg, process, THREAD_SUSPENDED);
}

void thread_wake(struct thread *t) {
    uint64_t flags = irq_save();
    if (t->state == THREAD_SLEEPING || t->state == THREAD_SUSPENDED) {
        t->state = THREAD_READY;
    }
    irq_restore(flags);
}

void thread_suspend_self(void) {
    uint64_t flags = irq_save();
    current->state = THREAD_SUSPENDED;
    schedule();
    irq_restore(flags);
}

struct thread *thread_current(void) {
    return current;
}

void thread_yield(void) {
    schedule();
}

void thread_sleep_ms(uint64_t ms) {
    uint64_t flags = irq_save();
    current->wake_tick = ticks_now + (ms * TIMER_HZ + 999) / 1000;
    if (current->wake_tick == ticks_now) {
        current->wake_tick++;
    }
    current->state = THREAD_SLEEPING;
    schedule();
    irq_restore(flags);
}

void thread_sleep_unless(uint64_t ms, volatile bool *a, volatile bool *b) {
    uint64_t flags = irq_save();
    if (*a || *b) {
        irq_restore(flags);
        return;
    }
    current->wake_tick = ticks_now + (ms * TIMER_HZ + 999) / 1000;
    if (current->wake_tick == ticks_now) {
        current->wake_tick++;
    }
    current->state = THREAD_SLEEPING;
    schedule();
    irq_restore(flags);
}

void thread_exit(void) {
    cpu_disable_interrupts();
    current->state = THREAD_DEAD;
    schedule();
    kpanic("un hilo terminado volvio a ejecutarse");
}

void sched_tick(uint64_t now) {
    ticks_now = now;
    for (struct thread *t = all_threads; t != NULL; t = t->next) {
        if (t->state == THREAD_SLEEPING && t->wake_tick <= now) {
            t->state = THREAD_READY;
        }
    }
    /* Turno de 10 ms: en cada pulso se pasa al siguiente hilo listo. */
    schedule();
}

uint64_t sched_lock(void) {
    return irq_save();
}

void sched_unlock(uint64_t flags) {
    irq_restore(flags);
}

struct thread *sched_threads(void) {
    return all_threads;
}

uint64_t sched_switches(void) {
    return switches;
}
