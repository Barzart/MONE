/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "console.h"
#include "cpu.h"
#include "elf.h"
#include "gdt.h"
#include "heap.h"
#include "pmm.h"
#include "nt.h"
#include "process.h"
#include "sched.h"
#include "vfs.h"
#include "vmm.h"


#define USER_STACK_TOP   0x00007ffffff00000ULL
#define USER_STACK_PAGES 16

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
    struct process *p = arg;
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
        : "i"((uint64_t)(GDT_USER_DATA | 3)), "r"(p->user_rsp),
          "i"((uint64_t)(GDT_USER_CODE | 3)), "r"(p->entry), "c"(p->entry_arg)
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

bool process_start(struct process *p) {
    p->thread = thread_create(p->name, enter_user_mode, p, p);
    if (p->thread == NULL) {
        process_abort(p);
        return false;
    }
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
    for (uint64_t i = 1; i <= USER_STACK_PAGES; i++) {
        uint64_t phys = pmm_alloc_page();
        if (phys == 0) {
            process_abort(p);
            return NULL;
        }
        vmm_map_in(p->space, USER_STACK_TOP - i * PAGE_SIZE, phys, VMM_WRITE | VMM_USER | VMM_NO_EXEC);
    }
    p->user_stack_top = USER_STACK_TOP;
    p->user_rsp = USER_STACK_TOP - 8;
    return process_start(p) ? p : NULL;
}

void process_exit(int code) {
    struct process *p = process_current();
    if (p == NULL) {
        kpanic("process_exit fuera de un proceso");
    }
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
    p->exit_code = code;
    p->state = PROCESS_EXITED;
    thread_exit();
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
     * la memoria del programa se devuelve. */
    if (p->space != 0) {
        vmm_destroy_space(p->space);
        p->space = 0;
    }
    p->thread = NULL;
}
