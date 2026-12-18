/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "console.h"
#include "cpu.h"
#include "gdt.h"
#include "pmm.h"
#include "process.h"
#include "sched.h"
#include "syscall.h"
#include "timer.h"
#include "vmm.h"

void syscall_entry(void);

#define MSR_EFER  0xc0000080
#define MSR_STAR  0xc0000081
#define MSR_LSTAR 0xc0000082
#define MSR_FMASK 0xc0000084

#define USER_LIMIT     0x0000800000000000ULL
#define MAX_WRITE      4096

void syscall_init(void) {
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | 1); /* Activar SYSCALL/SYSRET. */
    /* SYSCALL carga CS = 0x08 y SS = 0x10; SYSRET carga CS = 0x18 + 16 = 0x28
     * y SS = 0x18 + 8 = 0x20, ambos con nivel de privilegio 3. */
    wrmsr(MSR_STAR, ((uint64_t)0x18 << 48) | ((uint64_t)GDT_KERNEL_CODE << 32));
    wrmsr(MSR_LSTAR, (uint64_t)syscall_entry);
    wrmsr(MSR_FMASK, 0x200 | 0x400 | 0x100); /* Al entrar: sin interrupciones, DF y TF a 0. */
}

/* Comprueba que [addr, addr+len) es memoria del programa que este puede leer. */
static bool user_readable(uint64_t addr, uint64_t len) {
    if (len == 0) {
        return true;
    }
    if (addr >= USER_LIMIT || len > USER_LIMIT - addr) {
        return false;
    }
    uint64_t space = process_space(process_current());
    for (uint64_t page = addr & ~(PAGE_SIZE - 1); page < addr + len; page += PAGE_SIZE) {
        uint64_t flags = 0;
        if (vmm_lookup_in(space, page, &flags) == 0 || !(flags & VMM_USER)) {
            return false;
        }
    }
    return true;
}

static int64_t sys_write(uint64_t buf, uint64_t len) {
    if (len > MAX_WRITE) {
        len = MAX_WRITE;
    }
    if (!user_readable(buf, len)) {
        return -1;
    }
    const char *text = (const char *)buf;
    uint64_t flags = console_lock();
    for (uint64_t i = 0; i < len; i++) {
        console_putc(text[i]);
    }
    console_unlock(flags);
    return (int64_t)len;
}

int64_t syscall_dispatch(uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
    (void)a3; (void)a4; (void)a5;
    switch (num) {
    case SYS_EXIT:
        process_exit((int)a1);
    case SYS_WRITE:
        return sys_write(a1, a2);
    case SYS_SLEEP:
        thread_sleep_ms(a1);
        return 0;
    case SYS_GETPID:
        return process_current()->pid;
    case SYS_YIELD:
        thread_yield();
        return 0;
    case SYS_UPTIME:
        return (int64_t)(timer_ticks() * 1000 / TIMER_HZ);
    default:
        return -1;
    }
}
