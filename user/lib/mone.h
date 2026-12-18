/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Biblioteca mínima para programas de MONE: llamadas al sistema y texto.
 * Es provisional: en la etapa de compatibilidad la sustituirá ntdll. */
#ifndef MONE_USER_H
#define MONE_USER_H

#include <stddef.h>
#include <stdint.h>

#define SYS_EXIT   0
#define SYS_WRITE  1
#define SYS_SLEEP  2
#define SYS_GETPID 3
#define SYS_YIELD  4
#define SYS_UPTIME 5

static inline int64_t mone_syscall(uint64_t num, uint64_t a1, uint64_t a2) {
    int64_t ret;
    __asm__ volatile ("syscall"
                      : "=a"(ret)
                      : "a"(num), "D"(a1), "S"(a2)
                      : "rcx", "r11", "rdx", "r8", "r9", "r10", "memory");
    return ret;
}

__attribute__((noreturn)) static inline void mone_exit(int code) {
    mone_syscall(SYS_EXIT, (uint64_t)code, 0);
    __builtin_unreachable();
}

static inline int64_t mone_write(const char *text, size_t len) {
    return mone_syscall(SYS_WRITE, (uint64_t)text, len);
}

static inline void mone_sleep(uint64_t ms) {
    mone_syscall(SYS_SLEEP, ms, 0);
}

static inline int mone_getpid(void) {
    return (int)mone_syscall(SYS_GETPID, 0, 0);
}

static inline void mone_yield(void) {
    mone_syscall(SYS_YIELD, 0, 0);
}

static inline uint64_t mone_uptime(void) {
    return (uint64_t)mone_syscall(SYS_UPTIME, 0, 0);
}

void mone_print(const char *text);
void mone_print_number(int64_t value);

int main(void);

#endif
