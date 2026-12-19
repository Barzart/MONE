/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Llamadas al sistema de MONE desde las DLL de compatibilidad.
 * Las DLL siguen la convención de llamada de Windows x64, pero la
 * instrucción syscall usa la de MONE: número en rax, argumentos en rdi,
 * rsi y rdx (ver kernel/src/syscall.h). */
#ifndef MONE_WIN_SYSCALL_H
#define MONE_WIN_SYSCALL_H

#include <stdint.h>

#define MONE_SYS_EXIT   0
#define MONE_SYS_WRITE  1
#define MONE_SYS_SLEEP  2
#define MONE_SYS_GETPID 3
#define MONE_SYS_YIELD  4
#define MONE_SYS_UPTIME 5

static inline int64_t mone_syscall3(uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3) {
    int64_t ret;
    register uint64_t rdx __asm__("rdx") = a3;
    __asm__ volatile ("syscall"
                      : "=a"(ret), "+D"(a1), "+S"(a2), "+r"(rdx)
                      : "a"(num)
                      : "rcx", "r11", "r8", "r9", "r10", "memory");
    return ret;
}

#endif
