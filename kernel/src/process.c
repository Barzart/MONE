/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "console.h"
#include "cpu.h"
#include "elf.h"
#include "firewall.h"
#include "gdt.h"
#include "heap.h"
#include "pmm.h"
#include "nt.h"
#include "desktop.h"
#include "process.h"
#include "netsock.h"
#include "sched.h"
#include "random.h"
#include "vfs.h"
#include "vmm.h"


#define USER_STACK_TOP   0x00007ffffff00000ULL
#define USER_STACK_PAGES 16

void nt_wake_waiters(struct process *p);

static struct process *processes;
static int next_pid = 1;

static void copy_name(char *dst, const char *src) {
    size_t i = 0;
    for (; src[i] != '\0' && i < 31; i++) {
        dst[i] = src[i];
    }
    dst[i] = '\0';
}

/* Primer código del hilo de un proceso: salta a modo usuario con iretq. */
static void enter_user_mode(void *arg) {
    (void)arg;
    process_user_return(); /* Pudo pedirse que termine antes de empezar. */
    struct thread *t = thread_current();
    cpu_disable_interrupts();
    __asm__ volatile (
        "pushq %0\n\t"   /* SS */
        "pushq %1\n\t"   /* RSP */
        "pushq $0x202\n\t" /* RFLAGS: interrupciones activadas. */
        "pushq %2\n\t"   /* CS */
        "pushq %3\n\t"   /* RIP */
        "xorl %%eax, %%eax\n\t"
        "xorl %%ebx, %%ebx\n\t"
        "xorl %%edx, %%edx\n\t"
        "xorl %%esi, %%esi\n\t"
        "xorl %%edi, %%edi\n\t"
        "xorl %%ebp, %%ebp\n\t"
        "iretq"
        :
        : "i"((uint64_t)(GDT_USER_DATA | 3)), "r"(t->user_rsp),
          "i"((uint64_t)(GDT_USER_CODE | 3)), "r"(t->user_rip), "c"(t->user_arg)
        : "memory"
    );
    __builtin_unreachable();
}

struct process *process_create(const char *name) {
    struct process *p = kzalloc(sizeof(*p));
    if (p == NULL) {
        return NULL;
    }
    copy_name(p->name, name);
    p->user = *users_current();
    struct process *parent = process_current();
    const char *iso = thread_current()->spawn_isolate_dir;
    p->net_blocked = firewall_inherits_block(parent);
    if (parent != NULL && parent->isolated) {
        p->isolated = true;
        for (size_t i = 0; i < sizeof(p->app_dir); i++) p->app_dir[i] = parent->app_dir[i];
    } else if (iso != NULL) {
        p->isolated = true;
        size_t i = 0;
        for (; iso[i] != '\0' && i + 1 < sizeof(p->app_dir); i++) p->app_dir[i] = iso[i];
        p->app_dir[i] = '\0';
    }
    uint32_t r[2];
    random_bytes(r, sizeof(r));
    p->aslr_stack = (uint64_t)(r[0] & 0xffff) * PAGE_SIZE;                /* hasta 256 MiB */
    p->aslr_bottom = (uint64_t)(r[1] & 0xff) * 0x10000ULL;               /* hasta 16 MiB */
    p->space = vmm_create_space();
    if (p->space == 0) {
        kfree(p);
        return NULL;
    }
    p->state = PROCESS_RUNNING;
    __asm__ volatile ("cli");
    p->pid = next_pid++;
    p->next = processes;
    processes = p;
    __asm__ volatile ("sti");
    return p;
}

/* Deja el proceso como terminado sin haber llegado a correr. */
void process_abort(struct process *p) {
    desktop_process_gone(p);
    net_sockets_cleanup(p);
    if (p->windows) {
        nt_process_cleanup(p);
    }
    if (p->space != 0) {
        vmm_destroy_space(p->space);
        p->space = 0;
    }
    p->exit_code = -1;
    p->state = PROCESS_EXITED;
}

struct thread *process_add_thread(struct process *p, uint64_t rip, uint64_t rsp, uint64_t arg, uint64_t gs_base) {
    struct thread *t = thread_create_suspended(p->name, enter_user_mode, NULL, p);
    if (t == NULL) {
        return NULL;
    }
    t->user_rip = rip;
    t->user_rsp = rsp;
    t->user_arg = arg;
    t->gs_base = gs_base;
    uint64_t flags;
    __asm__ volatile ("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    p->live_threads++;
    p->thread_refs++;
    if (flags & 0x200) __asm__ volatile ("sti");
    return t;
}

bool process_start(struct process *p) {
    p->thread = process_add_thread(p, p->entry, p->user_rsp, p->entry_arg, p->gs_base);
    if (p->thread == NULL) {
        process_abort(p);
        return false;
    }
    thread_wake(p->thread);
    return true;
}

struct process *process_spawn(const char *name, const void *elf, size_t size) {
    struct process *p = process_create(name);
    if (p == NULL) {
        return NULL;
    }
    if (!elf_load(p->space, elf, size, &p->entry)) {
        process_abort(p);
        return NULL;
    }
    uint64_t stack_top = USER_STACK_TOP - p->aslr_stack;
    for (uint64_t i = 1; i <= USER_STACK_PAGES; i++) {
        uint64_t phys = pmm_alloc_page();
        if (phys == 0) {
            process_abort(p);
            return NULL;
        }
        vmm_map_in(p->space, stack_top - i * PAGE_SIZE, phys, VMM_WRITE | VMM_USER | VMM_NO_EXEC);
    }
    p->user_stack_top = stack_top;
    p->user_rsp = stack_top - 8;
    return process_start(p) ? p : NULL;
}

void process_kill_others(void) {
    struct thread *self = thread_current();
    uint64_t flags;
    __asm__ volatile ("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    for (struct thread *t = sched_threads(); t != NULL; t = t->next) {
        if (t->process == self->process && t != self && t->state != THREAD_DEAD) {
            /* No se le corta en seco (podría tener tomado un recurso del
             * kernel): termina él mismo al volver hacia el programa. */
            t->kill_pending = true;
            thread_wake(t);
        }
    }
    if (flags & 0x200) __asm__ volatile ("sti");
}

void process_kill(struct process *p, int code) {
    uint64_t flags = sched_lock();
    if (!p->terminating) {
        p->terminating = true;
        p->exit_code = code;
        p->nt_exit_status = (uint32_t)code;
    }
    for (struct thread *t = sched_threads(); t != NULL; t = t->next) {
        if (t->process == p && t->state != THREAD_DEAD) {
            t->kill_pending = true;
            thread_wake(t);
        }
    }
    sched_unlock(flags);
}

void process_user_return(void) {
    struct thread *t = thread_current();
    if (t->process == NULL) {
        return;
    }
    for (;;) {
        if (t->kill_pending) {
            process_thread_exit(t->process->terminating ? t->process->exit_code : t->kill_code);
        }
        if (t->suspend_count == 0) {
            return;
        }
        thread_suspend_self(); /* Hasta NtResumeThread o hasta que lo terminen. */
    }
}

void process_thread_exit(int code) {
    struct thread *t = thread_current();
    struct process *p = t->process;
    if (p == NULL) {
        kpanic("process_thread_exit fuera de un proceso");
    }
    cpu_disable_interrupts();
    p->live_threads--;
    bool last = p->live_threads <= 0;
    if (!p->terminating) {
        p->exit_code = code; /* Sin TerminateProcess, el proceso sale con el código del último hilo. */
    }
    cpu_enable_interrupts();
    if (p->windows) {
        nt_thread_exit(t, last ? (uint32_t)p->exit_code : (uint32_t)code, last);
    }
    if (last) {
        desktop_process_gone(p); /* Sus ventanas, si abrió alguna. */
        net_sockets_cleanup(p);  /* Y sus conexiones de red. */
        if (p->windows) {
            nt_process_cleanup(p); /* Handles y memoria virtual. */
        }
        /* Cerrar lo que el programa dejó abierto (también si falló). */
        for (int i = 0; i < PROCESS_MAX_FILES; i++) {
            if (p->files[i] != NULL) {
                vfs_close(p->files[i]);
                p->files[i] = NULL;
            }
        }
        p->state = PROCESS_EXITED;
        nt_wake_waiters(p); /* Quien espera que termine (su padre) sigue ya. */
    }
    thread_exit();
}

void process_exit(int code) {
    struct process *p = process_current();
    if (p == NULL) {
        kpanic("process_exit fuera de un proceso");
    }
    if (!p->terminating) {
        p->terminating = true;
        p->exit_code = code;
    }
    process_kill_others();
    process_thread_exit(code);
}

int process_wait(struct process *p) {
    while (p->state != PROCESS_EXITED) {
        thread_sleep_ms(10);
    }
    return p->exit_code;
}

uint64_t process_space(struct process *p) {
    return p->space;
}

struct process *process_current(void) {
    return thread_current()->process;
}

struct process *process_list(void) {
    return processes;
}

void process_release(struct process *p) {
    /* El registro del proceso se conserva (para ps y process_wait);
     * la memoria del programa se devuelve cuando se liberó su último hilo. */
    if (--p->thread_refs > 0) {
        return;
    }
    if (p->space != 0) {
        vmm_destroy_space(p->space);
        p->space = 0;
    }
    p->thread = NULL;
}
