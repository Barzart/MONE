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

void syscall_entry(void);

#define MSR_EFER  0xc0000080
#define MSR_STAR  0xc0000081
#define MSR_LSTAR 0xc0000082
#define MSR_FMASK 0xc0000084

#define USER_LIMIT     0x0000800000000000ULL
#define MAX_WRITE      4096
#define MAX_PATH       512
#define MAX_IO         (1024 * 1024)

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

/* Igual, pero además el programa puede escribir ahí. */
static bool user_writable(uint64_t addr, uint64_t len) {
    if (!user_readable(addr, len)) {
        return false;
    }
    uint64_t space = process_space(process_current());
    for (uint64_t page = addr & ~(PAGE_SIZE - 1); page < addr + len; page += PAGE_SIZE) {
        uint64_t flags = 0;
        vmm_lookup_in(space, page, &flags);
        if (!(flags & VMM_WRITE)) {
            return false;
        }
    }
    return true;
}

/* Copia una cadena del programa al kernel. false si no es válida o es muy larga. */
static bool copy_user_string(uint64_t addr, char *out, size_t size) {
    for (size_t i = 0; i < size; i++) {
        if ((i == 0 || ((addr + i) & (PAGE_SIZE - 1)) == 0) && !user_readable(addr + i, 1)) {
            return false;
        }
        out[i] = ((const char *)addr)[i];
        if (out[i] == '\0') {
            return true;
        }
    }
    return false;
}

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
    if (!user_writable(buf, len)) return FAT_ERR_INVALID;
    return vfs_read(f, (void *)buf, len);
}

static int64_t sys_fwrite(uint64_t fd, uint64_t buf, uint64_t len) {
    struct vfs_file *f = get_file(fd);
    if (f == NULL) return FAT_ERR_INVALID;
    if (len > MAX_IO) len = MAX_IO;
    if (!user_readable(buf, len)) return FAT_ERR_INVALID;
    return vfs_write(f, (const void *)buf, len);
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
