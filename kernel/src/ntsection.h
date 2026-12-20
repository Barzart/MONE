/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Objetos de los programas de Windows compartidos entre nt*.c. */
#ifndef MONE_NTSECTION_H
#define MONE_NTSECTION_H

#include "nt.h"

#define STATUS_PARTIAL_COPY        0x8000000du
#define STATUS_NOT_MAPPED_VIEW     0xc0000019u
#define STATUS_INVALID_VIEW_SIZE   0xc000001fu
#define STATUS_SECTION_NOT_IMAGE   0xc0000049u
#define STATUS_INVALID_ADDRESS     0xc0000141u
#define STATUS_NOT_SAME_DEVICE     0xc00000d4u

#define NT_NAME_MAX 260

/* Sección: un archivo (o una imagen .exe/.dll) para proyectar en memoria. */
struct nt_section {
    struct ntobj obj;
    bool image;            /* SEC_IMAGE */
    const uint8_t *data;   /* Contenido del archivo (memoria del kernel). */
    size_t size;
    bool owns_data;        /* Si no, data es de la caché de archivos del sistema. */
    uint8_t info[0x40];    /* SECTION_IMAGE_INFORMATION */
    uint64_t max_size;
    uint32_t prot;
    uint64_t *pages;       /* Memoria compartida sin archivo: sus páginas físicas. */
    uint64_t npages;
    uint16_t nt_name[NT_NAME_MAX]; /* Nombre NT del archivo (UTF-16), para consultas. */
};

/* Archivo abierto (también la consola y \Device\Null). */
enum nt_file_kind {
    NT_FILE_DISK,
    NT_FILE_DIR,
    NT_FILE_CONSOLE_IN,
    NT_FILE_CONSOLE_OUT,
    NT_FILE_NULL,
};

struct vfs_file;

struct nt_file {
    struct ntobj obj;
    enum nt_file_kind kind;
    struct vfs_file *vf;    /* NULL si se abrió sin permiso de lectura ni escritura. */
    char path[256];         /* Ruta de MONE. */
    char nt_path[300];      /* Ruta NT con la que se abrió. */
    uint32_t access;
    uint32_t options;
    bool delete_on_close;
    uint32_t dir_next;      /* Siguiente entrada al listar una carpeta. */
    uint32_t console_mode;
};

/* Objeto "hilo" de un hilo del kernel (se crea la primera vez). */
struct ntobj *nt_thread_object(struct thread *t);
/* Crea un handle para o y lo escribe en out (dirección del programa). */
ntstatus nt_return_handle(struct process *p, struct ntobj *o, uint64_t out);
/* Abre la consola para un proceso nuevo (handles de entrada y salida). */
struct nt_file *nt_console_open(bool input);

/* Señala un evento (al terminar una operación de E/S). */
void nt_event_set(struct process *p, uint64_t handle);

/* Hilo de Windows. */
struct nt_thread {
    struct ntobj obj;
    struct thread *thread;  /* NULL cuando ya terminó. */
    struct process *process;
    int tid;
    uint64_t teb;
    uint64_t stack;         /* Pila reservada por el kernel (0: la del hilo principal). */
    uint64_t start;         /* Función con la que empezó (para ThreadQuerySetWin32StartAddress). */
    bool exited;
    uint32_t exit_status;
};

/* Lee el archivo del handle para una sección. */
void nt_wake_waiters(struct process *p);
/* El hilo t termina: suelta sus mutex (quedan "abandonados"). */
void nt_mutants_abandon(struct thread *t);

ntstatus nt_file_section_data(struct process *p, uint64_t file_handle, struct nt_section *s);
ntstatus nt_map_section(struct process *p, struct nt_section *s, uint64_t *base, uint64_t offset,
                        uint64_t *view_size, uint32_t prot);

/* Escribe un UNICODE_STRING seguido de su texto en un búfer del programa
 * (formato de MemoryMappedFilenameInformation, ObjectNameInformation...). */
/* ret_len64: el largo devuelto es SIZE_T (8 bytes); si no, ULONG (4). */
ntstatus nt_put_unicode_result(const uint16_t *text, uint64_t buf, uint64_t len, uint64_t ret_len,
                               bool ret_len64);

/* Archivo de la caché del sistema (DLL, tablas de idioma): se lee una sola
 * vez y se comparte. false si no existe. */
bool nt_cache_file(const char *path, const uint8_t **data, size_t *size);

/* Convierte una ruta NT (\??\C:\windows\...) a una ruta de MONE. */
enum nt_path_kind {
    NT_PATH_FILE,      /* Archivo o carpeta del disco. */
    NT_PATH_CONSOLE,   /* \Device\ConDrv\... */
    NT_PATH_NULL,      /* \Device\Null */
    NT_PATH_INVALID,
};
enum nt_path_kind nt_path_to_mone(const char *nt, char *out, size_t size);
/* Y al revés: ruta de MONE a C:\... en UTF-16 (para nombres de archivos). */
void nt_mone_to_dos(const char *mone, uint16_t *out, size_t count);

#endif
