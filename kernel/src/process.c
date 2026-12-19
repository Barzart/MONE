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
#include "pe.h"
#include "process.h"
#include "sched.h"
#include "vfs.h"
#include "vmm.h"

void *memcpy(void *dest, const void *src, size_t n);

#define USER_STACK_TOP   0x00007ffffff00000ULL
#define USER_STACK_PAGES 16

/* Páginas especiales de los programas de Windows. */
#define WIN_TEB      0x00007fffff000000ULL /* Bloque del hilo (gs:0). */
#define WIN_PEB      0x00007fffff001000ULL /* Bloque del proceso. */
#define WIN_EXIT     0x00007fffff002000ULL /* Código al que vuelve la entrada del .exe. */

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

static void put64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}

/* Página nueva, a cero, en el espacio del proceso. Devuelve su memoria en el kernel. */
static uint8_t *new_user_page(uint64_t space, uint64_t va, uint64_t flags) {
    uint64_t phys = pmm_alloc_page();
    if (phys == 0) return NULL;
    vmm_map_in(space, va, phys, flags);
    return phys_to_virt(phys);
}

/* Lo que un programa de Windows espera encontrar al empezar: el TEB en gs,
 * el PEB, y una pila con espacio reservado (32 bytes) y una dirección de
 * vuelta que termina el proceso con el valor devuelto. */
static bool setup_windows(struct process *p, uint64_t image_base) {
    uint8_t *teb = new_user_page(p->space, WIN_TEB, VMM_USER | VMM_WRITE | VMM_NO_EXEC);
    uint8_t *peb = new_user_page(p->space, WIN_PEB, VMM_USER | VMM_WRITE | VMM_NO_EXEC);
    uint8_t *code = new_user_page(p->space, WIN_EXIT, VMM_USER);
    if (teb == NULL || peb == NULL || code == NULL) return false;
    put64(teb + 0x08, USER_STACK_TOP);                                   /* StackBase */
    put64(teb + 0x10, USER_STACK_TOP - USER_STACK_PAGES * PAGE_SIZE);    /* StackLimit */
    put64(teb + 0x30, WIN_TEB);                                          /* Self */
    put64(teb + 0x40, (uint64_t)p->pid);                                 /* ClientId.UniqueProcess */
    put64(teb + 0x60, WIN_PEB);                                          /* ProcessEnvironmentBlock */
    put64(peb + 0x10, image_base);                                       /* ImageBaseAddress */
    /* mov %rax,%rdi; xor %eax,%eax (SYS_EXIT); syscall; ud2 */
    static const uint8_t exit_code[] = { 0x48, 0x89, 0xc7, 0x31, 0xc0, 0x0f, 0x05, 0x0f, 0x0b };
    memcpy(code, exit_code, sizeof(exit_code));
    /* Al entrar: rsp termina en 8 (como tras un call), con la vuelta en [rsp]. */
    p->user_rsp = p->user_stack_top - 40;
    uint64_t phys = vmm_lookup_in(p->space, p->user_rsp, NULL);
    put64((uint8_t *)phys_to_virt(phys), WIN_EXIT);
    p->entry_arg = WIN_PEB;
    p->gs_base = WIN_TEB;
    return true;
}

struct process *process_spawn(const char *name, const void *elf, size_t size) {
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

    bool windows = pe_is_pe(elf, size);
    uint64_t image_base = 0;
    bool loaded = windows ? pe_load(p->space, elf, size, &p->entry, &image_base)
                          : elf_load(p->space, elf, size, &p->entry);
    if (!loaded) {
        vmm_destroy_space(p->space);
        kfree(p);
        return NULL;
    }

    for (uint64_t i = 1; i <= USER_STACK_PAGES; i++) {
        uint64_t phys = pmm_alloc_page();
        if (phys == 0) {
            vmm_destroy_space(p->space);
            kfree(p);
            return NULL;
        }
        vmm_map_in(p->space, USER_STACK_TOP - i * PAGE_SIZE, phys, VMM_WRITE | VMM_USER | VMM_NO_EXEC);
    }
    p->user_stack_top = USER_STACK_TOP;
    p->user_rsp = USER_STACK_TOP - 8;

    p->state = PROCESS_RUNNING;
    __asm__ volatile ("cli");
    p->pid = next_pid++;
    p->next = processes;
    processes = p;
    __asm__ volatile ("sti");

    if (windows && !setup_windows(p, image_base)) {
        vmm_destroy_space(p->space);
        p->space = 0;
        p->state = PROCESS_EXITED;
        p->exit_code = -1;
        return NULL;
    }

    p->thread = thread_create(name, enter_user_mode, p, p);
    if (p->thread == NULL) {
        p->state = PROCESS_EXITED;
        p->exit_code = -1;
        return NULL;
    }
    return p;
}

void process_exit(int code) {
    struct process *p = process_current();
    if (p == NULL) {
        kpanic("process_exit fuera de un proceso");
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
