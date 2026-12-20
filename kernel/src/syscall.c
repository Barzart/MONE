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
#include "vfs.h"
#include "vmm.h"
#include "heap.h"
#include "fat.h"
#include "interrupts.h"
#include "nt.h"
#include "usercopy.h"

void syscall_entry(void);

#define MSR_EFER  0xc0000080
#define MSR_STAR  0xc0000081
#define MSR_LSTAR 0xc0000082
#define MSR_FMASK 0xc0000084

#define MAX_WRITE      4096
#define MAX_PATH       512
#define MAX_IO         (1024 * 1024)

void syscall_init(void) {
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | 1); /* Activar SYSCALL/SYSRET. */
    /* SYSCALL carga CS = 0x08 y SS = 0x10; SYSRET carga CS = 0x18 + 16 = 0x28
     * y SS = 0x18 + 8 = 0x20, ambos con nivel de privilegio 3. */
    wrmsr(MSR_STAR, ((uint64_t)0x18 << 48) | ((uint64_t)GDT_KERNEL_CODE << 32));
    wrmsr(MSR_LSTAR, (uint64_t)syscall_entry);
    /* Al entrar: sin interrupciones, DF, TF y AC a 0 (AC en 1 abriría la
     * memoria del programa al kernel con SMAP activa). */
    wrmsr(MSR_FMASK, 0x200 | 0x400 | 0x100 | 0x40000);
}

/* Copia una cadena del programa al kernel. false si no es válida o es muy larga. */
static bool copy_user_string(uint64_t addr, char *out, size_t size) {
    for (size_t i = 0; i < size; i++) {
        if (!copy_from_user(&out[i], addr + i, 1)) {
            return false;
        }
        if (out[i] == '\0') {
            return true;
        }
    }
    return false;
}

/* Los datos del programa pasan siempre por un búfer del kernel: el kernel
 * nunca usa directamente un puntero del programa (otro hilo podría quitar
 * esa memoria a mitad de la operación, y SMAP no lo permite). */
#define BOUNCE_SIZE 65536

static struct vfs_file *get_file(uint64_t fd) {
    struct process *p = process_current();
    return fd < PROCESS_MAX_FILES ? p->files[fd] : NULL;
}

static int64_t sys_open(uint64_t path_addr, uint64_t mode) {
    char path[MAX_PATH];
    if (!copy_user_string(path_addr, path, sizeof(path))) {
        return FAT_ERR_INVALID;
    }
    struct process *p = process_current();
    int fd = 0;
    while (fd < PROCESS_MAX_FILES && p->files[fd] != NULL) {
        fd++;
    }
    if (fd == PROCESS_MAX_FILES) {
        return FAT_ERR_FULL;
    }
    int flags = (int)(mode & (VFS_READ | VFS_WRITE | VFS_CREATE | VFS_TRUNCATE | VFS_APPEND));
    int err;
    struct vfs_file *f = vfs_open(path, flags, &err);
    if (f == NULL) {
        return err;
    }
    p->files[fd] = f;
    return fd;
}

static int64_t sys_read(uint64_t fd, uint64_t buf, uint64_t len) {
    struct vfs_file *f = get_file(fd);
    if (f == NULL) return FAT_ERR_INVALID;
    if (len > MAX_IO) len = MAX_IO;
    if (!user_range_ok(buf, len)) return FAT_ERR_INVALID;
    uint8_t *tmp = kmalloc(BOUNCE_SIZE);
    if (tmp == NULL) return FAT_ERR_FULL;
    int64_t total = 0;
    while ((uint64_t)total < len) {
        uint64_t want = len - (uint64_t)total < BOUNCE_SIZE ? len - (uint64_t)total : BOUNCE_SIZE;
        int64_t n = vfs_read(f, tmp, want);
        if (n < 0) { if (total == 0) total = n; break; }
        if (n > 0 && !copy_to_user(buf + (uint64_t)total, tmp, (size_t)n)) { total = FAT_ERR_INVALID; break; }
        total += n;
        if ((uint64_t)n < want) break;
    }
    kfree(tmp);
    return total;
}

static int64_t sys_fwrite(uint64_t fd, uint64_t buf, uint64_t len) {
    struct vfs_file *f = get_file(fd);
    if (f == NULL) return FAT_ERR_INVALID;
    if (len > MAX_IO) len = MAX_IO;
    if (!user_range_ok(buf, len)) return FAT_ERR_INVALID;
    uint8_t *tmp = kmalloc(BOUNCE_SIZE);
    if (tmp == NULL) return FAT_ERR_FULL;
    int64_t total = 0;
    while ((uint64_t)total < len) {
        uint64_t want = len - (uint64_t)total < BOUNCE_SIZE ? len - (uint64_t)total : BOUNCE_SIZE;
        if (!copy_from_user(tmp, buf + (uint64_t)total, (size_t)want)) { if (total == 0) total = FAT_ERR_INVALID; break; }
        int64_t n = vfs_write(f, tmp, want);
        if (n < 0) { if (total == 0) total = n; break; }
        total += n;
        if ((uint64_t)n < want) break;
    }
    kfree(tmp);
    return total;
}

static int64_t sys_close(uint64_t fd) {
    struct vfs_file *f = get_file(fd);
    if (f == NULL) return FAT_ERR_INVALID;
    vfs_close(f);
    process_current()->files[fd] = NULL;
    return 0;
}

static int64_t sys_path_op(uint64_t num, uint64_t a1, uint64_t a2) {
    char *paths = kmalloc(2 * MAX_PATH);
    if (paths == NULL) return FAT_ERR_FULL;
    int64_t ret;
    if (!copy_user_string(a1, paths, MAX_PATH)
        || (num == SYS_RENAME && !copy_user_string(a2, paths + MAX_PATH, MAX_PATH))) {
        ret = FAT_ERR_INVALID;
    } else if (num == SYS_REMOVE) {
        ret = vfs_remove(paths);
    } else if (num == SYS_MKDIR) {
        ret = vfs_mkdir(paths);
    } else {
        ret = vfs_rename(paths, paths + MAX_PATH);
    }
    kfree(paths);
    return ret;
}

static int64_t sys_write(uint64_t buf, uint64_t len) {
    if (len > MAX_WRITE) {
        len = MAX_WRITE;
    }
    char text[MAX_WRITE];
    if (!copy_from_user(text, buf, len)) {
        return -1;
    }
    uint64_t flags = console_lock();
    for (uint64_t i = 0; i < len; i++) {
        console_putc(text[i]);
    }
    console_unlock(flags);
    return (int64_t)len;
}

static int64_t mone_syscall(uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3) {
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
    case SYS_OPEN:
        return sys_open(a1, a2);
    case SYS_READ:
        return sys_read(a1, a2, a3);
    case SYS_FWRITE:
        return sys_fwrite(a1, a2, a3);
    case SYS_CLOSE:
        return sys_close(a1);
    case SYS_SEEK: {
        struct vfs_file *f = get_file(a1);
        return f != NULL ? vfs_seek(f, (int64_t)a2, (int)a3) : FAT_ERR_INVALID;
    }
    case SYS_REMOVE:
    case SYS_MKDIR:
    case SYS_RENAME:
        return sys_path_op(num, a1, a2);
    case SYS_FSIZE: {
        struct vfs_file *f = get_file(a1);
        return f != NULL ? (int64_t)vfs_size(f) : FAT_ERR_INVALID;
    }
    default:
        return -1;
    }
}

/* Lo llama syscall_entry con los registros del programa. Los programas de
 * Windows usan los números de llamada de ntdll; los de MONE, los propios. */
void syscall_dispatch(struct interrupt_frame *f) {
    struct process *p = process_current();
    if (p->windows) {
        nt_syscall(f);
    } else {
        f->rax = (uint64_t)mone_syscall(f->rax, f->rdi, f->rsi, f->rdx);
    }
    process_user_return();
}
