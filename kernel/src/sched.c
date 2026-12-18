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
        vmm_switch_space(next->process != NULL ? process_space(next->process) : vmm_kernel_space());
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

struct thread *thread_create(const char *name, thread_entry entry, void *arg, struct process *process) {
    struct thread *t = kzalloc(sizeof(*t));
    void *stack = kmalloc(KERNEL_STACK_SIZE);
    if (t == NULL || stack == NULL) {
        kfree(t);
        kfree(stack);
        return NULL;
    }
    copy_name(t->name, name);
    t->kstack = stack;
    t->kstack_top = ((uint64_t)stack + KERNEL_STACK_SIZE) & ~0xfULL;
    t->process = process;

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
    t->state = THREAD_READY;
    struct thread **link = &all_threads;
    while (*link != NULL) {
        link = &(*link)->next;
    }
    *link = t;
    irq_restore(flags);
    return t;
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

struct thread *sched_threads(void) {
    return all_threads;
}

uint64_t sched_switches(void) {
    return switches;
}
