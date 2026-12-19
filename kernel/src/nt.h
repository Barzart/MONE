/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Programas de Windows: el kernel de MONE atiende las llamadas al sistema de
 * la ntdll.dll de Wine (las funciones Nt*), igual que lo haría el kernel de
 * Windows. Aquí están las definiciones comunes a nt*.c. */
#ifndef MONE_NT_H
#define MONE_NT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "interrupts.h"

struct process;
struct thread;

typedef uint32_t ntstatus;

#define STATUS_SUCCESS                  0x00000000u
#define STATUS_WAIT_0                   0x00000000u
#define STATUS_ABANDONED_WAIT_0         0x00000080u
#define STATUS_USER_APC                 0x000000c0u
#define STATUS_TIMEOUT                  0x00000102u
#define STATUS_PENDING                  0x00000103u
#define STATUS_OBJECT_NAME_EXISTS       0x40000000u
#define STATUS_IMAGE_NOT_AT_BASE        0x40000003u
#define STATUS_BUFFER_OVERFLOW          0x80000005u
#define STATUS_NO_MORE_FILES            0x80000006u
#define STATUS_NO_MORE_ENTRIES          0x8000001au
#define STATUS_UNSUCCESSFUL             0xc0000001u
#define STATUS_NOT_IMPLEMENTED          0xc0000002u
#define STATUS_INVALID_INFO_CLASS       0xc0000003u
#define STATUS_INFO_LENGTH_MISMATCH     0xc0000004u
#define STATUS_ACCESS_VIOLATION         0xc0000005u
#define STATUS_INVALID_HANDLE           0xc0000008u
#define STATUS_INVALID_CID              0xc000000bu
#define STATUS_INVALID_PARAMETER        0xc000000du
#define STATUS_NO_SUCH_FILE             0xc000000fu
#define STATUS_INVALID_DEVICE_REQUEST   0xc0000010u
#define STATUS_END_OF_FILE              0xc0000011u
#define STATUS_NO_MEMORY                0xc0000017u
#define STATUS_CONFLICTING_ADDRESSES    0xc0000018u
#define STATUS_UNABLE_TO_FREE_VM        0xc000001au
#define STATUS_ACCESS_DENIED            0xc0000022u
#define STATUS_BUFFER_TOO_SMALL         0xc0000023u
#define STATUS_OBJECT_TYPE_MISMATCH     0xc0000024u
#define STATUS_NOT_LOCKED               0xc000002au
#define STATUS_OBJECT_NAME_INVALID      0xc0000033u
#define STATUS_OBJECT_NAME_NOT_FOUND    0xc0000034u
#define STATUS_OBJECT_NAME_COLLISION    0xc0000035u
#define STATUS_OBJECT_PATH_NOT_FOUND    0xc000003au
#define STATUS_SECTION_TOO_BIG          0xc0000040u
#define STATUS_MUTANT_NOT_OWNED         0xc0000046u
#define STATUS_SEMAPHORE_LIMIT_EXCEEDED 0xc0000047u
#define STATUS_INVALID_PAGE_PROTECTION  0xc0000045u
#define STATUS_DELETE_PENDING           0xc0000056u
#define STATUS_NOT_ALL_ASSIGNED         0x00000106u
#define STATUS_DISK_FULL                0xc000007fu
#define STATUS_INVALID_IMAGE_FORMAT     0xc000007bu
#define STATUS_MEMORY_NOT_ALLOCATED     0xc00000a0u
#define STATUS_FILE_IS_A_DIRECTORY      0xc00000bau
#define STATUS_NOT_SUPPORTED            0xc00000bbu
#define STATUS_INTERNAL_ERROR           0xc00000e5u
#define STATUS_DIRECTORY_NOT_EMPTY      0xc0000101u
#define STATUS_NOT_A_DIRECTORY          0xc0000103u
#define STATUS_PROCESS_IS_TERMINATING   0xc000010au
#define STATUS_THREAD_IS_TERMINATING    0xc000004bu
#define STATUS_SUSPEND_COUNT_EXCEEDED   0xc000004au
#define STATUS_INSUFFICIENT_RESOURCES   0xc000009au
#define STATUS_INVALID_IMAGE_NOT_MZ     0xc000012fu
#define STATUS_NOT_FOUND                0xc0000225u
#define STATUS_NO_TOKEN                 0xc000007cu
#define STATUS_DLL_NOT_FOUND            0xc0000135u
#define STATUS_PORT_NOT_SET             0xc0000353u

/* Protección de páginas (PAGE_*) y tipos de memoria (MEM_*). */
#define PAGE_NOACCESS          0x01
#define PAGE_READONLY          0x02
#define PAGE_READWRITE         0x04
#define PAGE_WRITECOPY         0x08
#define PAGE_EXECUTE           0x10
#define PAGE_EXECUTE_READ      0x20
#define PAGE_EXECUTE_READWRITE 0x40
#define PAGE_EXECUTE_WRITECOPY 0x80
#define PAGE_GUARD             0x100
#define PAGE_NOCACHE           0x200
#define PAGE_WRITECOMBINE      0x400

#define MEM_COMMIT      0x00001000u
#define MEM_RESERVE     0x00002000u
#define MEM_DECOMMIT    0x00004000u
#define MEM_RELEASE     0x00008000u
#define MEM_FREE        0x00010000u
#define MEM_PRIVATE     0x00020000u
#define MEM_MAPPED      0x00040000u
#define MEM_RESET       0x00080000u
#define MEM_TOP_DOWN    0x00100000u
#define MEM_IMAGE       0x01000000u

#define NT_CURRENT_PROCESS ((uint64_t)-1)
#define NT_CURRENT_THREAD  ((uint64_t)-2)

/* Direcciones fijas en los programas de Windows. */
#define NT_USER_SHARED_DATA 0x7ffe0000ULL
#define NT_USER_MIN         0x10000ULL
#define NT_USER_MAX         0x7fffffff0000ULL  /* Primera dirección que no es del programa. */
#define NT_ALLOC_GRANULARITY 0x10000ULL
#define NT_MAX_THREADS       256       /* Hilos por programa. */
#define NT_MAX_PROCESSES     64        /* Programas abiertos a la vez. */

/* --- Objetos y handles --- */

enum nt_type {
    NT_FILE = 1,
    NT_SECTION,
    NT_EVENT,
    NT_MUTANT,
    NT_SEMAPHORE,
    NT_PROCESS,
    NT_THREAD,
    NT_DIRECTORY,
    NT_KEY,
    NT_TOKEN,
    NT_KEYED_EVENT,
    NT_TIMER,
    NT_COMPLETION,
};

struct ntobj {
    enum nt_type type;
    int refs;
    void (*destroy)(struct ntobj *obj);
    /* Para esperar: ¿está señalado? consume: lo pide una espera que termina. */
    bool (*signaled)(struct ntobj *obj, struct thread *t);
    void (*consume)(struct ntobj *obj, struct thread *t);
};

void ntobj_init(struct ntobj *o, enum nt_type type, void (*destroy)(struct ntobj *));
void ntobj_ref(struct ntobj *o);
void ntobj_unref(struct ntobj *o);

/* Handles del proceso actual. */
ntstatus nt_handle_new(struct process *p, struct ntobj *o, uint64_t *handle);
/* Busca el objeto (sin sumar referencia). type 0: cualquiera. */
struct ntobj *nt_handle_get(struct process *p, uint64_t handle, enum nt_type type);
ntstatus nt_handle_close(struct process *p, uint64_t handle);
void nt_handles_close_all(struct process *p);

/* --- Memoria virtual de un programa de Windows (ntmem.c) --- */

struct nt_section;

struct uvm_region {
    uint64_t base;
    uint64_t size;
    uint32_t type;          /* MEM_PRIVATE, MEM_MAPPED o MEM_IMAGE. */
    uint32_t alloc_prot;
    uint32_t *prot;         /* Por página: 0 = reservada sin memoria; si no, PAGE_*. */
    struct nt_section *section;
    bool locked;            /* El programa no puede cambiarla ni liberarla (KUSER_SHARED_DATA). */
    struct uvm_region *next;
};

struct uvm_region *uvm_find(struct process *p, uint64_t addr);
/* Reserva [base, base+size). base 0: elige el kernel. Devuelve la región o NULL. */
struct uvm_region *uvm_reserve(struct process *p, uint64_t base, uint64_t size, uint32_t type,
                               uint32_t prot, bool top_down);
ntstatus uvm_commit(struct process *p, uint64_t addr, uint64_t size, uint32_t prot);
void uvm_release(struct process *p, struct uvm_region *r);
void uvm_destroy(struct process *p);
/* Memoria nueva ya utilizable (reserva + asignación). 0 si falla. */
uint64_t uvm_alloc(struct process *p, uint64_t size, uint32_t prot);
/* Escribe/lee en la memoria de un proceso aunque no sea el actual. */
bool uvm_write(struct process *p, uint64_t va, const void *src, size_t n);
bool uvm_read(struct process *p, uint64_t va, void *dst, size_t n);

/* Proyecta una imagen PE (sus secciones, con reubicaciones) en el proceso.
 * *base: dirección preferida o 0. Devuelve STATUS_SUCCESS o
 * STATUS_IMAGE_NOT_AT_BASE si tuvo que moverla. */
ntstatus uvm_map_image(struct process *p, const uint8_t *file, size_t size, uint64_t *base,
                       uint64_t *image_size, struct nt_section *section);

/* Información de una imagen PE (SECTION_IMAGE_INFORMATION). */
bool pe_image_info(const uint8_t *file, size_t size, uint8_t out[0x40]);
/* Dirección (RVA) de una función exportada por nombre, o 0. */
uint32_t pe_export_rva(const uint8_t *file, size_t size, const char *name);

/* --- Llamadas --- */

/* Argumentos de una llamada: los 4 primeros en registros, el resto en la pila. */
struct nt_args {
    uint64_t a[17];
};

typedef ntstatus (*nt_handler)(struct interrupt_frame *f, const uint64_t *a);

void nt_syscall(struct interrupt_frame *f);
/* Si es true, se muestra cada llamada (comando "rastreo" de la consola). */
extern bool nt_trace;

/* Cadena de un UNICODE_STRING del programa pasada a UTF-8. */
bool nt_get_ustring(uint64_t ustr, char *out, size_t size, size_t *len_out);
/* Ruta de un OBJECT_ATTRIBUTES (sin directorio raíz) en UTF-8. */
ntstatus nt_get_object_name(uint64_t attr, char *out, size_t size);

/* Escribe IO_STATUS_BLOCK. */
void nt_set_iosb(uint64_t iosb, ntstatus status, uint64_t info);

/* Libera handles y memoria virtual de un proceso de Windows. */
void nt_process_cleanup(struct process *p);
/* Un hilo termina: avisa a quien lo espera y, si no es el último, libera su
 * pila y su TEB. */
void nt_thread_exit(struct thread *t, uint32_t status, bool last);
/* Candado de las llamadas de Windows de un proceso. Para esperar, usar
 * nt_sleep_ms y nt_yield, que lo sueltan mientras tanto. */
void nt_lock(struct process *p);
void nt_unlock(struct process *p);
void nt_sleep_ms(uint64_t ms);
void nt_yield(void);

/* Arranca un programa .exe. Devuelve NULL si no se pudo. */
struct process *nt_spawn(const char *name, const char *path, const void *data, size_t size);

/* Lo que un programa elige para el hijo que crea (CreateProcess). Las
 * cadenas son UTF-16 terminadas en 0; NULL = lo de siempre. */
struct nt_spawn_opts {
    const uint16_t *curdir, *cmdline, *title;
    const uint16_t *env;        /* Bloque "A=b\0...\0\0". */
    size_t env_bytes;
    struct ntobj *std[3];       /* Entrada, salida y errores (NULL: la consola). */
    bool suspended;             /* El hilo principal empieza detenido. */
    const char *args;           /* Sin cmdline: argumentos (UTF-8) tras el programa. */
};
struct process *nt_spawn_ex(const char *name, const char *path, const void *data, size_t size,
                            const struct nt_spawn_opts *o);

/* Falla de un programa de Windows: se le entrega como excepción (SEH).
 * false si no se pudo y hay que terminarlo. */
bool nt_exception(struct interrupt_frame *f, uint64_t vector, uint64_t cr2);

/* Tiempo de Windows: intervalos de 100 ns desde 1601. */
uint64_t nt_system_time(void);
/* Actualiza la página KUSER_SHARED_DATA (la llama el temporizador). */
void nt_tick(void);

/* Consola de los programas: escribe texto UTF-8. */
void nt_console_write(const char *s, size_t n);

/* Número de llamada del puente que usa ntdll para sus llamadas "unix". */
#define NT_UNIX_CALL 0x7f00

/* Valor que devuelve una llamada que ya dejó todos los registros listos
 * (NtContinue): el dispatcher no toca rax. */
#define NT_FRAME_SET 0xfffffffeu

/* Llamadas implementadas (cada una en su archivo nt*.c). */
#define NT_IMPL(name) ntstatus nt_##name(struct interrupt_frame *f, const uint64_t *a);
#include "nt_impl.def"
#undef NT_IMPL

#endif
