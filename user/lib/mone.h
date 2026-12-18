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
#define SYS_OPEN   6
#define SYS_READ   7
#define SYS_FWRITE 8
#define SYS_CLOSE  9
#define SYS_SEEK   10
#define SYS_REMOVE 11
#define SYS_MKDIR  12
#define SYS_RENAME 13
#define SYS_FSIZE  14

/* Modos de mone_open (se pueden combinar con |). */
#define MONE_READ     0x01
#define MONE_WRITE    0x02
#define MONE_CREATE   0x04  /* Crear si no existe. */
#define MONE_TRUNCATE 0x08  /* Vaciar al abrir. */
#define MONE_APPEND   0x10  /* Escribir siempre al final. */

/* Errores (valores negativos que devuelven las funciones de archivos). */
#define MONE_ERR_IO        -1
#define MONE_ERR_NOT_FOUND -2
#define MONE_ERR_EXISTS    -3
#define MONE_ERR_NOT_DIR   -4
#define MONE_ERR_IS_DIR    -5
#define MONE_ERR_NOT_EMPTY -6
#define MONE_ERR_FULL      -7
#define MONE_ERR_BAD_NAME  -8
#define MONE_ERR_TOO_BIG   -9
#define MONE_ERR_INVALID   -10
#define MONE_ERR_READ_ONLY -11

static inline int64_t mone_syscall3(uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3) {
    int64_t ret;
    register uint64_t rdx __asm__("rdx") = a3;
    /* El kernel no conserva rdi, rsi ni rdx: van como entrada y salida. */
    __asm__ volatile ("syscall"
                      : "=a"(ret), "+D"(a1), "+S"(a2), "+r"(rdx)
                      : "a"(num)
                      : "rcx", "r11", "r8", "r9", "r10", "memory");
    return ret;
}

static inline int64_t mone_syscall(uint64_t num, uint64_t a1, uint64_t a2) {
    return mone_syscall3(num, a1, a2, 0);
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

/* --- Archivos --- */

static inline int mone_open(const char *path, int mode) {
    return (int)mone_syscall(SYS_OPEN, (uint64_t)path, (uint64_t)mode);
}

static inline int64_t mone_read(int fd, void *buf, size_t len) {
    return mone_syscall3(SYS_READ, (uint64_t)fd, (uint64_t)buf, len);
}

static inline int64_t mone_fwrite(int fd, const void *data, size_t len) {
    return mone_syscall3(SYS_FWRITE, (uint64_t)fd, (uint64_t)data, len);
}

static inline int mone_close(int fd) {
    return (int)mone_syscall(SYS_CLOSE, (uint64_t)fd, 0);
}

static inline int64_t mone_seek(int fd, int64_t offset, int whence) {
    return mone_syscall3(SYS_SEEK, (uint64_t)fd, (uint64_t)offset, (uint64_t)whence);
}

static inline int64_t mone_fsize(int fd) {
    return mone_syscall(SYS_FSIZE, (uint64_t)fd, 0);
}

static inline int mone_remove(const char *path) {
    return (int)mone_syscall(SYS_REMOVE, (uint64_t)path, 0);
}

static inline int mone_mkdir(const char *path) {
    return (int)mone_syscall(SYS_MKDIR, (uint64_t)path, 0);
}

static inline int mone_rename(const char *from, const char *to) {
    return (int)mone_syscall(SYS_RENAME, (uint64_t)from, (uint64_t)to);
}

void mone_print(const char *text);
void mone_print_number(int64_t value);

int main(void);

#endif
