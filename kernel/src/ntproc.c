/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Procesos e hilos de Windows: arranque de un .exe, información del proceso
 * y del hilo, fin del programa, NtContinue y excepciones.
 *
 * Al arrancar, el kernel prepara lo mismo que Windows: proyecta ntdll.dll y
 * el .exe, crea el PEB, el TEB, la pila y los parámetros del proceso (línea
 * de órdenes, carpeta actual, variables de entorno, consola) y empieza en
 * LdrInitializeThunk de ntdll. Desde ahí ntdll carga las demás DLL, llama a
 * sus DllMain y salta a la entrada del programa. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "console.h"
#include "cpu.h"
#include "gdt.h"
#include "heap.h"
#include "nt.h"
#include "ntsection.h"
#include "pe.h"
#include "pmm.h"
#include "rtc.h"
#include "process.h"
#include "random.h"
#include "sched.h"
#include "timer.h"
#include "usercopy.h"
#include "utf8.h"
#include "vfs.h"
#include "vmm.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

/* Posiciones en las estructuras de Windows (x64). */
#define PEB_BEING_DEBUGGED          0x002
#define PEB_IMAGE_BASE              0x010
#define PEB_PROCESS_PARAMETERS      0x020
#define PEB_API_SET_MAP             0x068
#define PEB_NUMBER_OF_PROCESSORS    0x0b8
#define PEB_HEAP_SEGMENT_RESERVE    0x0c8
#define PEB_HEAP_SEGMENT_COMMIT     0x0d0
#define PEB_HEAP_DECOMMIT_TOTAL     0x0d8
#define PEB_HEAP_DECOMMIT_BLOCK     0x0e0
#define PEB_OS_MAJOR                0x118
#define PEB_OS_MINOR                0x11c
#define PEB_OS_BUILD                0x120
#define PEB_OS_PLATFORM             0x124
#define PEB_IMAGE_SUBSYSTEM         0x128
#define PEB_IMAGE_SUBSYSTEM_MAJOR   0x12c
#define PEB_IMAGE_SUBSYSTEM_MINOR   0x130
#define PEB_SESSION_ID              0x2c0

#define TEB_STACK_BASE              0x008
#define TEB_STACK_LIMIT             0x010
#define TEB_SELF                    0x030
#define TEB_CLIENT_ID               0x040
#define TEB_PEB                     0x060
#define TEB_ACTCTX_STACK            0x290
#define TEB_ACTCTX_STACK_PTR        0x2c8
#define TEB_STATIC_UNICODE          0x1258
#define TEB_STATIC_UNICODE_BUFFER   0x1268
#define TEB_DEALLOCATION_STACK      0x1478
#define TEB_SIZE                    0x2000
/* La ntdll de Wine guarda datos propios tras el TEB (mensajes de
 * depuración, en +0x2000 + TEB32) y tras el PEB (opciones de depuración, en
 * +0x2000), así que se reservan bloques más grandes. */
#define TEB_BLOCK                   0x4000
#define PEB_BLOCK                   0x3000
#define WINE_DEBUG_OPTIONS          0x2000
#define WINE_DEBUG_ERR              (1 << 1)

#define PP_SIZE                     0x410
#define PP_MAX_LENGTH               0x000
#define PP_LENGTH                   0x004
#define PP_FLAGS                    0x008
#define PP_STDIN                    0x020
#define PP_STDOUT                   0x028
#define PP_STDERR                   0x030
#define PP_CURDIR                   0x038
#define PP_DLL_PATH                 0x050
#define PP_IMAGE_PATH               0x060
#define PP_COMMAND_LINE             0x070
#define PP_ENVIRONMENT              0x080
#define PP_WINDOW_TITLE             0x0b0
#define PP_DESKTOP                  0x0c0
#define PP_SHELL_INFO               0x0d0
#define PP_RUNTIME_INFO             0x0e0
#define PP_ENVIRONMENT_SIZE         0x3f0

#define CTX_FLAGS                   0x30
#define CTX_MXCSR                   0x34
#define CTX_SEGCS                   0x38
#define CTX_SEGDS                   0x3a
#define CTX_SEGES                   0x3c
#define CTX_SEGFS                   0x3e
#define CTX_SEGGS                   0x40
#define CTX_SEGSS                   0x42
#define CTX_EFLAGS                  0x44
#define CTX_RAX                     0x78
#define CTX_RSP                     0x98
#define CTX_RIP                     0xf8
#define CTX_FLTSAVE                 0x100
#define CTX_SIZE                    0x4d0

#define CONTEXT_AMD64           0x00100000u
#define CONTEXT_CONTROL         (CONTEXT_AMD64 | 0x01)
#define CONTEXT_INTEGER         (CONTEXT_AMD64 | 0x02)
#define CONTEXT_SEGMENTS        (CONTEXT_AMD64 | 0x04)
#define CONTEXT_FLOATING_POINT  (CONTEXT_AMD64 | 0x08)
#define CONTEXT_FULL            (CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_FLOATING_POINT)

#define USER_CS ((uint64_t)(GDT_USER_CODE | 3))
#define USER_SS ((uint64_t)(GDT_USER_DATA | 3))

/* Idioma: español (México). */
#define MONE_LCID 0x080a

static bool memcmp_bytes(const uint8_t *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (a[i] != (uint8_t)b[i]) return false;
    }
    return true;
}

static void put16(uint8_t *b, uint16_t v) { memcpy(b, &v, 2); }
static void put32(uint8_t *b, uint32_t v) { memcpy(b, &v, 4); }
static void put64(uint8_t *b, uint64_t v) { memcpy(b, &v, 8); }
static uint64_t get64(const uint8_t *b) { uint64_t v; memcpy(&v, b, 8); return v; }
static uint32_t get32(const uint8_t *b) { uint32_t v; memcpy(&v, b, 4); return v; }

/* --- KUSER_SHARED_DATA: una página común a todos los programas --- */

static uint64_t shared_page;
static uint64_t boot_time;  /* Hora de Windows al arrancar (100 ns desde 1601). */

static uint64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (uint64_t)((int64_t)era * 146097 + (int64_t)doe - 719468); /* Días desde 1970. */
}

uint64_t nt_system_time(void) {
    if (boot_time == 0) {
        struct rtc_time t;
        uint64_t secs = 0;
        if (rtc_read(&t)) {
            secs = days_from_civil(t.year, t.month, t.day) * 86400ull
                 + t.hour * 3600ull + t.minute * 60ull + t.second;
        }
        /* De 1970 a 1601 hay 11644473600 segundos. El reloj de la PC está en
         * hora local; MONE la trata como UTC (zona horaria 0) por ahora. */
        boot_time = (secs + 11644473600ull) * 10000000ull - timer_ticks() * (10000000 / TIMER_HZ);
    }
    return boot_time + timer_ticks() * (10000000 / TIMER_HZ);
}

static uint8_t *usd(void) {
    return shared_page != 0 ? phys_to_virt(shared_page) : NULL;
}

static void cpuid(uint32_t leaf, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    __asm__ volatile ("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(0));
}

static bool usd_init(void) {
    if (shared_page != 0) return true;
    shared_page = pmm_alloc_page();
    if (shared_page == 0) return false;
    uint8_t *u = usd();
    put32(u + 0x004, 1u << 24);                 /* TickCountMultiplier */
    const char *root = "C:\\windows";
    for (int i = 0; root[i] != '\0'; i++) put16(u + 0x30 + i * 2, (uint16_t)root[i]); /* NtSystemRoot */
    put32(u + 0x244, 2 * 1024 * 1024);          /* LargePageMinimum */
    put32(u + 0x260, 19045);                    /* NtBuildNumber */
    put32(u + 0x264, 1);                        /* NtProductType: estación de trabajo */
    u[0x268] = 1;                               /* ProductTypeIsValid */
    put16(u + 0x26a, 9);                        /* NativeProcessorArchitecture: AMD64 */
    put32(u + 0x26c, 10);                       /* NtMajorVersion */
    put32(u + 0x270, 0);                        /* NtMinorVersion */
    uint32_t a, b, c, d;
    cpuid(1, &a, &b, &c, &d);
    uint8_t *feat = u + 0x274;                  /* ProcessorFeatures */
    feat[1] = 1;                                /* PF_FLOATING_POINT_EMULATED: no; [0] precision errata */
    feat[1] = 0;
    feat[3] = (d >> 23) & 1;                    /* MMX */
    feat[6] = (d >> 25) & 1;                    /* XMMI (SSE) */
    feat[8] = (d >> 4) & 1;                     /* RDTSC */
    feat[9] = 1;                                /* PAE */
    feat[10] = (d >> 26) & 1;                   /* XMMI64 (SSE2) */
    feat[12] = 1;                               /* NX */
    feat[13] = (c >> 0) & 1;                    /* SSE3 */
    feat[14] = (c >> 13) & 1;                   /* CMPXCHG16B */
    feat[17] = 1;                               /* COMPARE64_EXCHANGE128 */
    feat[36] = (c >> 9) & 1;                    /* SSSE3 */
    feat[37] = (c >> 19) & 1;                   /* SSE4_1 */
    feat[38] = (c >> 20) & 1;                   /* SSE4_2 */
    u[0x2d5] = 2;                               /* NXSupportPolicy: OptIn */
    put32(u + 0x2e8, (uint32_t)pmm_total_pages()); /* NumberOfPhysicalPages */
    put64(u + 0x300, 10000000);                 /* QpcFrequency */
    put32(u + 0x308, 0);                        /* SystemCall: usar la instrucción syscall */
    put32(u + 0x3c0, 1);                        /* ActiveProcessorCount */
    put16(u + 0x3c4, 1);                        /* ActiveGroupCount */
    nt_tick();
    return true;
}

/* KSYSTEM_TIME: LowPart, High1Time, High2Time (en ese orden de escritura). */
static void put_ksystem_time(uint8_t *b, uint64_t v) {
    volatile uint32_t *w = (volatile uint32_t *)b;
    w[2] = (uint32_t)(v >> 32);
    w[0] = (uint32_t)v;
    w[1] = (uint32_t)(v >> 32);
}

void nt_tick(void) {
    uint8_t *u = usd();
    if (u == NULL) return;
    uint64_t ticks = timer_ticks();
    uint64_t interrupt_time = ticks * (10000000 / TIMER_HZ);
    put_ksystem_time(u + 0x008, interrupt_time);         /* InterruptTime */
    put_ksystem_time(u + 0x014, nt_system_time());       /* SystemTime */
    put_ksystem_time(u + 0x320, ticks * 1000 / TIMER_HZ); /* TickCount (ms) */
}

/* --- Objetos "proceso" e "hilo" --- */

struct nt_process_obj {
    struct ntobj obj;
    struct process *p;
};

static bool process_signaled(struct ntobj *o, struct thread *t) {
    (void)t;
    return ((struct nt_process_obj *)o)->p->state == PROCESS_EXITED;
}

static bool thread_signaled(struct ntobj *o, struct thread *t) {
    (void)t;
    return ((struct nt_thread *)o)->exited;
}

struct ntobj *nt_thread_object(struct thread *t) {
    if (t->ntobj != NULL) return t->ntobj;
    struct nt_thread *nt = kzalloc(sizeof(*nt));
    if (nt == NULL) return NULL;
    ntobj_init(&nt->obj, NT_THREAD, NULL);
    nt->obj.signaled = thread_signaled;
    nt->thread = t;
    nt->process = t->process;
    nt->tid = t->id;
    nt->teb = t->gs_base;
    t->ntobj = &nt->obj;
    return t->ntobj;
}

void nt_thread_exit(struct thread *t, uint32_t status, bool last) {
    nt_unlock(t->process); /* Si el hilo termina en medio de una llamada. */
    nt_mutants_abandon(t);
    struct nt_thread *nt = (struct nt_thread *)nt_thread_object(t);
    if (nt == NULL) return;
    uint64_t flags;
    __asm__ volatile ("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    nt->exited = true;
    nt->exit_status = status;
    nt->thread = NULL;
    t->ntobj = NULL;
    if (flags & 0x200) __asm__ volatile ("sti");
    nt_wake_waiters(nt->process); /* Quien espera a este hilo puede seguir. */
    if (!last && nt->process->space != 0) {
        /* La pila y el TEB que reservó el kernel ya no hacen falta. */
        struct uvm_region *r;
        if (nt->stack != 0 && (r = uvm_find(nt->process, nt->stack)) != NULL) uvm_release(nt->process, r);
        if (nt->stack != 0 && (r = uvm_find(nt->process, nt->teb)) != NULL) uvm_release(nt->process, r);
    }
    ntobj_unref(&nt->obj);
}

void nt_process_cleanup(struct process *p) {
    uint64_t flags = sched_lock();
    for (struct thread *t = sched_threads(); t != NULL; t = t->next) {
        if (t->process == p && t->ntobj != NULL) {
            nt_mutants_abandon(t);
            struct nt_thread *nt = (struct nt_thread *)t->ntobj;
            nt->exited = true;
            nt->exit_status = p->nt_exit_status;
            nt->thread = NULL;
            t->ntobj = NULL;
            ntobj_unref(&nt->obj);
        }
    }
    sched_unlock(flags);
    nt_handles_close_all(p);
    uvm_destroy(p);
}

/* --- Arranque de un .exe --- */

/* Escribe en el bloque de parámetros una cadena UTF-16 y su UNICODE_STRING. */
struct params_builder {
    uint8_t *buf;     /* Copia en el kernel del bloque. */
    size_t size;
    size_t pos;
    uint64_t user;    /* Dirección del bloque en el programa. */
};

static void params_string(struct params_builder *b, size_t field, const uint16_t *s, size_t max_chars) {
    size_t n = 0;
    while (s != NULL && s[n] != 0) n++;
    if (s == NULL) return; /* Cadena ausente: Buffer NULL (p. ej. DllPath, para la búsqueda normal). */
    size_t cap = (max_chars > n + 1 ? max_chars : n + 1) * 2;
    b->pos = (b->pos + 7) & ~7ull;
    if (b->pos + cap > b->size) return;
    if (n > 0) memcpy(b->buf + b->pos, s, n * 2);
    put16(b->buf + field, (uint16_t)(n * 2));
    put16(b->buf + field + 2, (uint16_t)cap);
    put64(b->buf + field + 8, b->user + b->pos);
    b->pos += cap;
}

static size_t ascii_to_utf16(const char *s, uint16_t *out, size_t count) {
    size_t n = 0;
    while (*s != '\0' && n + 1 < count) {
        uint32_t cp = utf8_next(&s);
        out[n++] = cp > 0xffff ? 0xfffd : (uint16_t)cp;
    }
    out[n] = 0;
    return n;
}

static const char *const environment[] = {
    "ALLUSERSPROFILE=C:\\ProgramData",
    "COMPUTERNAME=MONE",
    "HOMEDRIVE=C:",
    "HOMEPATH=\\usuarios\\",
    "NUMBER_OF_PROCESSORS=1",
    "OS=Windows_NT",
    "PATH=C:\\windows\\system32;C:\\windows;C:\\programas",
    "PATHEXT=.COM;.EXE;.BAT;.CMD",
    "PROCESSOR_ARCHITECTURE=AMD64",
    "ProgramFiles=C:\\Program Files",
    "SystemDrive=C:",
    "SystemRoot=C:\\windows",
    "TEMP=C:\\temp",
    "TMP=C:\\temp",
    "USERNAME=",
    "USERPROFILE=C:\\usuarios\\",
    "windir=C:\\windows",
};

static uint64_t build_params(struct process *p, const char *path, const uint64_t std[3],
                             const struct nt_spawn_opts *o) {
    struct params_builder b;
    /* Cabe todo: hasta 3 cadenas de 64 KiB (carpeta, línea de comandos y
     * título), el resto y el entorno. */
    b.size = 256 * 1024 + (o->env != NULL ? o->env_bytes : 0);
    b.user = uvm_alloc(p, b.size, PAGE_READWRITE);
    if (b.user == 0) return 0;
    b.buf = kzalloc(b.size);
    if (b.buf == NULL) return 0;
    b.pos = PP_SIZE;
    put32(b.buf + PP_FLAGS, 1);                /* PROCESS_PARAMS_FLAG_NORMALIZED */
    put64(b.buf + PP_STDIN, std[0]);
    put64(b.buf + PP_STDOUT, std[1]);
    put64(b.buf + PP_STDERR, std[2]);

    uint16_t image[300], dir[300];
    nt_mone_to_dos(path, image, 300);
    size_t n = 0;
    while (image[n] != 0) n++;
    /* Carpeta actual: la del programa, con "\" al final. */
    memcpy(dir, image, (n + 1) * 2);
    size_t cut = n;
    while (cut > 0 && dir[cut - 1] != '\\') cut--;
    dir[cut] = 0;
    /* Línea de comandos por omisión: "programa" y los argumentos. */
    size_t args_len = 0;
    if (o->args != NULL) {
        while (o->args[args_len] != '\0' && args_len < 4096) args_len++;
    }
    uint16_t *cmd = kmalloc((n + 4 + args_len) * 2);
    if (cmd == NULL) { kfree(b.buf); return 0; }
    size_t c = 0;
    cmd[c++] = '"';
    memcpy(cmd + c, image, n * 2);
    c += n;
    cmd[c++] = '"';
    if (args_len > 0) {
        cmd[c++] = ' ';
        const char *a = o->args, *end = o->args + args_len;
        while (a < end && *a != '\0') {
            uint32_t cp = utf8_next(&a);
            if (cp >= 0x10000) { /* Cabe: 4 bytes de UTF-8 dan 2 de UTF-16. */
                cp -= 0x10000;
                cmd[c++] = (uint16_t)(0xd800 | (cp >> 10));
                cmd[c++] = (uint16_t)(0xdc00 | (cp & 0x3ff));
            } else {
                cmd[c++] = (uint16_t)cp;
            }
        }
    }
    cmd[c] = 0;
    params_string(&b, PP_CURDIR, o->curdir != NULL ? o->curdir : dir, 260);
    params_string(&b, PP_DLL_PATH, NULL, 0);
    params_string(&b, PP_IMAGE_PATH, image, 0);
    params_string(&b, PP_COMMAND_LINE, o->cmdline != NULL ? o->cmdline : cmd, 0);
    kfree(cmd);
    params_string(&b, PP_WINDOW_TITLE, o->title != NULL ? o->title : image, 0);
    uint16_t desktop[20];
    ascii_to_utf16("WinSta0\\Default", desktop, 20);
    params_string(&b, PP_DESKTOP, desktop, 0);
    params_string(&b, PP_SHELL_INFO, NULL, 0);
    params_string(&b, PP_RUNTIME_INFO, NULL, 0);

    /* Variables de entorno: "NOMBRE=valor\0" ... "\0", en UTF-16. */
    b.pos = (b.pos + 15) & ~15ull;
    size_t env_start = b.pos;
    if (o->env != NULL && b.pos + o->env_bytes + 2 <= b.size) {
        /* El del padre, tal cual (ya termina en dos ceros). */
        memcpy(b.buf + b.pos, o->env, o->env_bytes);
        b.pos += o->env_bytes;
    } else {
        for (size_t i = 0; i < sizeof(environment) / sizeof(environment[0]); i++) {
            /* Las del usuario terminan con su nombre. */
            char line[128];
            size_t n = 0;
            for (const char *c = environment[i]; *c != '\0' && n + 1 < sizeof(line); c++) line[n++] = *c;
            if (line[n - 1] == '=' || line[n - 1] == '\\') {
                const char *who = p->user.name[0] != '\0' ? p->user.name : "usuario";
                for (const char *c = who; *c != '\0' && n + 1 < sizeof(line); c++) line[n++] = *c;
            }
            line[n] = '\0';
            uint16_t tmp[128];
            size_t len = ascii_to_utf16(line, tmp, 128);
            memcpy(b.buf + b.pos, tmp, (len + 1) * 2);
            b.pos += (len + 1) * 2;
        }
        put16(b.buf + b.pos, 0);
        b.pos += 2;
    }
    put64(b.buf + PP_ENVIRONMENT, b.user + env_start);
    put64(b.buf + PP_ENVIRONMENT_SIZE, b.pos - env_start);
    put32(b.buf + PP_MAX_LENGTH, (uint32_t)b.pos);
    put32(b.buf + PP_LENGTH, (uint32_t)b.pos);
    uvm_write(p, b.user, b.buf, b.pos);
    kfree(b.buf);
    return b.user;
}

/* Proyecta un archivo de datos (sin reubicar) en el proceso, solo lectura. */
static uint64_t map_data(struct process *p, const uint8_t *data, size_t size) {
    struct uvm_region *r = uvm_reserve(p, 0, size, MEM_MAPPED, PAGE_READONLY, false);
    if (r == NULL) return 0;
    if (uvm_commit(p, r->base, r->size, PAGE_READONLY) != STATUS_SUCCESS) {
        uvm_release(p, r);
        return 0;
    }
    uvm_write(p, r->base, data, size);
    return r->base;
}

/* El mapa de "API sets" (api-ms-win-*.dll → DLL real) va en apisetschema.dll. */
static uint64_t map_apiset(struct process *p) {
    const uint8_t *data;
    size_t size;
    if (!nt_cache_file(PE_SYSTEM_DIR "apisetschema.dll", &data, &size) || size < 0x40) return 0;
    uint32_t pe = get32(data + 0x3c);
    if (pe > size - 24) return 0;
    uint16_t nsec, opt;
    memcpy(&nsec, data + pe + 6, 2);
    memcpy(&opt, data + pe + 20, 2);
    const uint8_t *sec = data + pe + 24 + opt;
    for (uint16_t i = 0; i < nsec; i++, sec += 40) {
        if ((size_t)(sec + 40 - data) > size) return 0;
        if (memcmp_bytes(sec, ".apiset", 8)) {
            uint32_t raw = get32(sec + 20);
            uint32_t vsize = get32(sec + 8);
            if (raw >= size || vsize > size - raw || vsize < 16) return 0;
            if (get32(data + raw) != 6) return 0; /* Versión 6 del formato. */
            uint64_t base = map_data(p, data + raw, vsize);
            return base;
        }
    }
    return 0;
}

static struct process *fail(struct process *p, const char *why) {
    kprintf("MONE: no se pudo arrancar %s: %s\n", p->name, why);
    process_abort(p);
    return NULL;
}

/* Llena el TEB de un hilo (el id del hilo se escribe después). */
static bool write_teb(struct process *p, uint64_t teb, uint64_t stack, uint64_t stack_top) {
    uint8_t *b = kzalloc(TEB_SIZE);
    if (b == NULL) return false;
    put64(b + TEB_STACK_BASE, stack_top);
    put64(b + TEB_STACK_LIMIT, stack);
    put64(b + TEB_SELF, teb);
    put64(b + TEB_PEB, p->peb);
    put64(b + TEB_ACTCTX_STACK_PTR, teb + TEB_ACTCTX_STACK);
    put64(b + TEB_ACTCTX_STACK + 8, teb + TEB_ACTCTX_STACK + 8);   /* FrameListCache vacía */
    put64(b + TEB_ACTCTX_STACK + 16, teb + TEB_ACTCTX_STACK + 8);
    put16(b + TEB_STATIC_UNICODE + 2, 261 * 2);
    put64(b + TEB_STATIC_UNICODE + 8, teb + TEB_STATIC_UNICODE_BUFFER);
    put64(b + TEB_DEALLOCATION_STACK, stack);
    put64(b + TEB_CLIENT_ID, (uint64_t)p->pid);
    bool ok = uvm_write(p, teb, b, TEB_SIZE);
    kfree(b);
    return ok;
}

/* Contexto inicial de un hilo en lo alto de su pila (lo que NtContinue
 * restaura al final de LdrInitializeThunk): RtlUserThreadStart(rcx, rdx).
 * Devuelve su dirección, o 0. */
static uint64_t write_start_context(struct process *p, uint64_t stack_top, uint64_t rcx, uint64_t rdx) {
    uint8_t *b = kzalloc(CTX_SIZE);
    if (b == NULL) return 0;
    uint64_t rsp = stack_top - 0x28;
    put32(b + CTX_FLAGS, CONTEXT_FULL);
    put32(b + CTX_MXCSR, 0x1f80);
    put16(b + CTX_SEGCS, (uint16_t)USER_CS);
    put16(b + CTX_SEGDS, (uint16_t)USER_SS);
    put16(b + CTX_SEGES, (uint16_t)USER_SS);
    put16(b + CTX_SEGSS, (uint16_t)USER_SS);
    put32(b + CTX_EFLAGS, 0x200);
    put64(b + 0x80, rcx);                      /* Rcx */
    put64(b + 0x88, rdx);                      /* Rdx */
    put64(b + CTX_RSP, rsp);
    put64(b + CTX_RIP, p->nt_user_start);
    put16(b + CTX_FLTSAVE, 0x27f);             /* ControlWord */
    put32(b + CTX_FLTSAVE + 0x18, 0x1f80);     /* MxCsr */
    uint64_t ctx = ((rsp & ~15ull) - CTX_SIZE) & ~15ull;
    bool ok = uvm_write(p, ctx, b, CTX_SIZE);
    kfree(b);
    return ok ? ctx : 0;
}

/* Tamaño de la pila de un hilo: el pedido, o el del .exe, dentro de límites. */
static uint64_t stack_size_for(struct process *p, uint64_t requested) {
    uint64_t size = requested != 0 ? requested : get64(p->image_info + 0x10);
    if (size < 256 * 1024) size = 256 * 1024;
    if (size > 8 * 1024 * 1024) size = 8 * 1024 * 1024;
    return (size + 0xffff) & ~0xffffull;
}

struct process *nt_spawn(const char *name, const char *path, const void *data, size_t size) {
    static const struct nt_spawn_opts defaults;
    return nt_spawn_ex(name, path, data, size, &defaults);
}

struct process *nt_spawn_ex(const char *name, const char *path, const void *data, size_t size,
                            const struct nt_spawn_opts *o) {
    if (!usd_init()) return NULL;
    struct process *p = process_create(name);
    if (p == NULL) return NULL;
    p->windows = true;
    struct nt_process_obj *self = kzalloc(sizeof(*self));
    if (self == NULL) return fail(p, "falta memoria");
    ntobj_init(&self->obj, NT_PROCESS, NULL);
    self->obj.signaled = process_signaled;
    self->p = p;
    p->self = &self->obj;  /* Nunca se libera: el registro del proceso tampoco. */

    if (!pe_image_info(data, size, p->image_info)) return fail(p, "no es un programa de Windows de 64 bits");
    uint16_t characteristics;
    memcpy(&characteristics, p->image_info + 0x2c, 2);
    if (characteristics & 0x2000) return fail(p, "es una DLL, no un programa");

    /* Página compartida con la hora y la versión del sistema. */
    struct uvm_region *r = uvm_reserve(p, NT_USER_SHARED_DATA, NT_ALLOC_GRANULARITY, MEM_PRIVATE,
                                       PAGE_READONLY, false);
    if (r == NULL) return fail(p, "falta memoria");
    vmm_set_page(p->space, NT_USER_SHARED_DATA, shared_page, VMM_USER | VMM_NO_EXEC, true, true);
    r->prot[0] = PAGE_READONLY;
    r->locked = true; /* Es la misma página para todos: nadie puede escribirla. */

    /* ntdll.dll y el programa. */
    const uint8_t *ntdll;
    size_t ntdll_size;
    if (!nt_cache_file(PE_SYSTEM_DIR "ntdll.dll", &ntdll, &ntdll_size)) {
        return fail(p, "no se encontro " PE_SYSTEM_DIR "ntdll.dll");
    }
    uint64_t ntdll_base = 0, isize;
    ntstatus st = uvm_map_image(p, ntdll, ntdll_size, &ntdll_base, &isize, NULL);
    if (st != STATUS_SUCCESS && st != STATUS_IMAGE_NOT_AT_BASE) return fail(p, "ntdll.dll no es valida");
    uint32_t ldr_init = pe_export_rva(ntdll, ntdll_size, "LdrInitializeThunk");
    uint32_t user_start = pe_export_rva(ntdll, ntdll_size, "RtlUserThreadStart");
    if (ldr_init == 0 || user_start == 0) return fail(p, "ntdll.dll no tiene LdrInitializeThunk");
    p->ntdll_base = ntdll_base;
    /* Puente para las llamadas "unix" de ntdll (mensajes de depuración, hora). */
    uint32_t dispatcher = pe_export_rva(ntdll, ntdll_size, "__wine_unix_call_dispatcher");
    uint64_t bridge = uvm_alloc(p, PAGE_SIZE, PAGE_READWRITE);
    if (dispatcher == 0 || bridge == 0) return fail(p, "ntdll.dll no es la de Wine");
    static const uint8_t bridge_code[] = {
        0x4c, 0x8b, 0xd1,                    /* mov %rcx, %r10 */
        0xb8, 0x00, 0x7f, 0x00, 0x00,        /* mov $NT_UNIX_CALL, %eax */
        0x0f, 0x05,                          /* syscall */
        0xc3,                                /* ret */
    };
    uvm_write(p, bridge, bridge_code, sizeof(bridge_code));
    uvm_commit(p, bridge, PAGE_SIZE, PAGE_EXECUTE_READ);
    uvm_write(p, ntdll_base + dispatcher, &bridge, 8);

    uint64_t exe_base = 0;
    st = uvm_map_image(p, data, size, &exe_base, &isize, NULL);
    if (st != STATUS_SUCCESS && st != STATUS_IMAGE_NOT_AT_BASE) return fail(p, "el programa no es valido");
    p->image_base = exe_base;
    uint64_t entry = get64(p->image_info + 0x00);
    if (entry != 0) entry = entry - pe_preferred_base(data, size) + exe_base;
    put64(p->image_info, entry);

    /* Pila del hilo principal. */
    uint64_t stack_size = stack_size_for(p, 0);
    uint64_t stack = uvm_alloc(p, stack_size, PAGE_READWRITE);
    if (stack == 0) return fail(p, "falta memoria para la pila");
    uint64_t stack_top = stack + stack_size;

    /* Entrada, salida y errores: las que eligió el padre, o la consola (la
     * misma para todos los programas). */
    uint64_t std[3] = { 0, 0, 0 };
    for (int i = 0; i < 3; i++) {
        struct ntobj *obj = o->std[i];
        struct nt_file *con = NULL;
        if (obj == NULL) {
            con = nt_console_open(i == 0);
            if (con == NULL) return fail(p, "falta memoria");
            obj = &con->obj;
        }
        ntstatus hs = nt_handle_new(p, obj, &std[i]);
        if (con != NULL) ntobj_unref(&con->obj);
        if (hs != STATUS_SUCCESS) return fail(p, "falta memoria");
    }

    uint64_t params = build_params(p, path, std, o);
    uint64_t peb = uvm_alloc(p, PEB_BLOCK, PAGE_READWRITE);
    uint64_t teb = uvm_alloc(p, TEB_BLOCK, PAGE_READWRITE);
    uint64_t apiset = map_apiset(p);
    if (params == 0 || peb == 0 || teb == 0) return fail(p, "falta memoria");
    if (apiset == 0) return fail(p, "falta " PE_SYSTEM_DIR "apisetschema.dll");

    uint8_t *b = kzalloc(TEB_SIZE);
    if (b == NULL) return fail(p, "falta memoria");
    put64(b + PEB_IMAGE_BASE, exe_base);
    put64(b + PEB_PROCESS_PARAMETERS, params);
    put64(b + PEB_API_SET_MAP, apiset);
    put32(b + PEB_NUMBER_OF_PROCESSORS, 1);
    put64(b + PEB_HEAP_SEGMENT_RESERVE, 0x100000);
    put64(b + PEB_HEAP_SEGMENT_COMMIT, 0x10000);
    put64(b + PEB_HEAP_DECOMMIT_TOTAL, 0x10000);
    put64(b + PEB_HEAP_DECOMMIT_BLOCK, 0x1000);
    put32(b + PEB_OS_MAJOR, 10);
    put32(b + PEB_OS_MINOR, 0);
    put32(b + PEB_OS_BUILD, 19045);
    put32(b + PEB_OS_PLATFORM, 2);             /* VER_PLATFORM_WIN32_NT */
    put32(b + PEB_IMAGE_SUBSYSTEM, get32(p->image_info + 0x20));
    put32(b + PEB_IMAGE_SUBSYSTEM_MAJOR, *(uint16_t *)(p->image_info + 0x26));
    put32(b + PEB_IMAGE_SUBSYSTEM_MINOR, *(uint16_t *)(p->image_info + 0x24));
    put32(b + PEB_SESSION_ID, 1);
    uvm_write(p, peb, b, PAGE_SIZE);
    /* Opciones de depuración de Wine: ninguna con nombre; por omisión solo
     * los errores ("err:"). */
    uint8_t debug_default[16] = { WINE_DEBUG_ERR };
    uvm_write(p, peb + WINE_DEBUG_OPTIONS, debug_default, sizeof(debug_default));
    if (nt_trace) {
        /* Con el rastreo activo, Wine también cuenta qué hace al cargar DLL. */
        static const char names[][15] = { "actctx", "module" };
        for (int i = 0; i < 2; i++) {
            uint8_t entry[16] = { 0xf };
            memcpy(entry + 1, names[i], 15);
            uvm_write(p, peb + WINE_DEBUG_OPTIONS + i * 16, entry, 16);
        }
        uvm_write(p, peb + WINE_DEBUG_OPTIONS + 2 * 16, debug_default, sizeof(debug_default));
    }
    p->peb = peb;

    kfree(b);
    p->nt_thread_entry = ntdll_base + ldr_init;
    p->nt_user_start = ntdll_base + user_start;
    if (!write_teb(p, teb, stack, stack_top)) return fail(p, "falta memoria");
    uint64_t ctx = write_start_context(p, stack_top, entry, peb);
    if (ctx == 0) return fail(p, "falta memoria");

    p->entry = ntdll_base + ldr_init;
    p->entry_arg = ctx;
    p->user_rsp = ctx - 8;
    p->user_stack_top = stack_top;
    p->gs_base = teb;

    /* El id del hilo va en el TEB antes de que el hilo corra. */
    uint64_t flags;
    __asm__ volatile ("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    bool ok = process_start(p);
    if (ok) {
        uint64_t tid = (uint64_t)p->thread->id;
        uvm_write(p, teb + TEB_CLIENT_ID + 8, &tid, 8);
        if (o->suspended) p->thread->suspend_count = 1; /* Se detiene antes de entrar al programa. */
    }
    if (flags & 0x200) __asm__ volatile ("sti");
    return ok ? p : NULL;
}

/* --- Fin del programa --- */

/* NtTerminateProcess(handle, status) */
ntstatus nt_NtTerminateProcess(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct process *p = process_current();
    if (a[0] != 0) {
        struct nt_process_obj *po = (struct nt_process_obj *)nt_handle_get(p, a[0], NT_PROCESS);
        if (po == NULL) return STATUS_INVALID_HANDLE;
        if (po->p != p) {
            /* Otro programa (por ejemplo, un hijo): sus hilos terminan solos. */
            if (po->p->state == PROCESS_EXITED) return STATUS_PROCESS_IS_TERMINATING;
            process_kill(po->p, (int)(uint32_t)a[1]);
            return STATUS_SUCCESS;
        }
    }
    if (!p->terminating) {
        p->terminating = true;
        p->exit_code = (int)(uint32_t)a[1];
        p->nt_exit_status = (uint32_t)a[1];
    }
    /* handle 0: terminan los demás hilos; este sigue para despedirse de las DLL. */
    process_kill_others();
    if (a[0] == 0) return STATUS_SUCCESS;
    process_exit(p->exit_code);
}

/* NtTerminateThread(handle, status) */
ntstatus nt_NtTerminateThread(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct process *p = process_current();
    struct thread *self = thread_current();
    struct nt_thread *target = NULL;
    if (a[0] != 0 && a[0] != NT_CURRENT_THREAD) {
        target = (struct nt_thread *)nt_handle_get(p, a[0], NT_THREAD);
        if (target == NULL) return STATUS_INVALID_HANDLE;
    }
    if (target == NULL || target->thread == self) {
        process_thread_exit((int)(uint32_t)a[1]);
    }
    if (target->process != p) return STATUS_ACCESS_DENIED;
    if (target->exited || target->thread == NULL) return STATUS_SUCCESS;
    /* Otro hilo: termina él mismo en cuanto vuelva hacia el programa. */
    target->thread->kill_code = (int)(uint32_t)a[1];
    target->thread->kill_pending = true;
    thread_wake(target->thread);
    return STATUS_SUCCESS;
}

/* NtCreateThreadEx(*handle, access, attr, process, start, param, flags,
 *                  zero_bits, stack_commit, stack_reserve, attr_list) */
ntstatus nt_NtCreateThreadEx(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct process *p = process_current();
    if (nt_handle_get(p, a[3], NT_PROCESS) != p->self) return STATUS_NOT_IMPLEMENTED;
    uint32_t flags = (uint32_t)a[6];
    if (!user_range_ok(a[4], 1)) return STATUS_INVALID_PARAMETER;
    /* Cada hilo usa memoria del kernel: un programa no puede crear sin fin. */
    if (p->live_threads >= NT_MAX_THREADS) return STATUS_INSUFFICIENT_RESOURCES;
    uint64_t stack_size = stack_size_for(p, a[9]);
    uint64_t stack = uvm_alloc(p, stack_size, PAGE_READWRITE);
    uint64_t teb = uvm_alloc(p, TEB_BLOCK, PAGE_READWRITE);
    ntstatus st = STATUS_NO_MEMORY;
    struct thread *t = NULL;
    struct nt_thread *nt = NULL;
    uint64_t ctx;
    if (stack == 0 || teb == 0 || !write_teb(p, teb, stack, stack + stack_size)) goto fail;
    if ((ctx = write_start_context(p, stack + stack_size, a[4], a[5])) == 0) goto fail;
    t = process_add_thread(p, p->nt_thread_entry, ctx - 8, ctx, teb);
    if (t == NULL) goto fail;
    uint64_t tid = (uint64_t)t->id;
    uvm_write(p, teb + TEB_CLIENT_ID + 8, &tid, 8);
    nt = (struct nt_thread *)nt_thread_object(t);
    if (nt == NULL) {
        t->kill_pending = true;     /* Nunca llega a correr código del programa. */
        thread_wake(t);
        return STATUS_NO_MEMORY;
    }
    nt->stack = stack;
    nt->start = a[4];
    st = nt_return_handle(p, &nt->obj, a[0]);
    if (st != STATUS_SUCCESS) {
        t->kill_pending = true;
        thread_wake(t);
        return st;
    }
    /* Lista de atributos: el programa puede pedir el id del hilo y su TEB. */
    uint64_t total;
    if (a[10] != 0 && get_user64(a[10], &total) && total >= 8) {
        uint64_t count = (total - 8) / 32;
        if (count > 16) count = 16;
        for (uint64_t i = 0; i < count; i++) {
            uint64_t e[4]; /* Attribute, Size, ValuePtr, ReturnLength */
            if (!copy_from_user(e, a[10] + 8 + i * 32, sizeof(e))) break;
            uint64_t value[2] = { (uint64_t)p->pid, tid };
            size_t n = 0;
            if (e[0] == 0x10003) n = 16;                          /* PS_ATTRIBUTE_CLIENT_ID */
            else if (e[0] == 0x10004) { value[0] = teb; n = 8; }  /* PS_ATTRIBUTE_TEB_ADDRESS */
            if (n == 0) continue;
            if (e[1] < n) n = e[1];
            copy_to_user(e[2], value, n);
            if (e[3] != 0) put_user64(e[3], n);
        }
    }
    if (flags & 1) t->suspend_count = 1;  /* THREAD_CREATE_FLAGS_CREATE_SUSPENDED */
    thread_wake(t);
    return STATUS_SUCCESS;
fail:
    if (stack != 0) uvm_release(p, uvm_find(p, stack));
    if (teb != 0) uvm_release(p, uvm_find(p, teb));
    return st;
}

static struct nt_thread *thread_obj(uint64_t handle);

/* NtSuspendThread(handle, *prev) y NtResumeThread(handle, *prev) */
static ntstatus suspend_resume(const uint64_t *a, bool suspend) {
    struct nt_thread *nt = thread_obj(a[0]);
    if (nt == NULL) return STATUS_INVALID_HANDLE;
    /* Tener el handle basta: así el padre arranca el hilo de un hijo. */
    if (nt->exited || nt->thread == NULL) return STATUS_THREAD_IS_TERMINATING;
    struct thread *t = nt->thread;
    uint32_t prev = t->suspend_count;
    if (suspend) {
        if (prev >= 127) return STATUS_SUSPEND_COUNT_EXCEEDED;
        t->suspend_count = prev + 1; /* Se detiene al volver hacia el programa. */
    } else if (prev > 0) {
        t->suspend_count = prev - 1;
        if (prev == 1) thread_wake(t);
    }
    if (a[1] != 0 && !put_user32(a[1], prev)) return STATUS_ACCESS_VIOLATION;
    return STATUS_SUCCESS;
}

ntstatus nt_NtSuspendThread(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    return suspend_resume(a, true);
}

ntstatus nt_NtResumeThread(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    return suspend_resume(a, false);
}

/* --- Contexto de los registros --- */

static void context_to_frame(const uint8_t *c, struct interrupt_frame *f) {
    uint32_t flags = get32(c + CTX_FLAGS);
    if ((flags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
        f->rip = get64(c + CTX_RIP);
        /* Una dirección no canónica haría fallar iretq dentro del kernel: se
         * cambia por 0, que falla ya en el programa y le llega como excepción. */
        if (f->rip >= USER_LIMIT) f->rip = 0;
        f->rsp = get64(c + CTX_RSP);
        f->rbp = get64(c + 0xa0);
        /* Solo los bits que puede tocar un programa, con interrupciones activas. */
        f->rflags = (get32(c + CTX_EFLAGS) & 0x00000cd5u) | 0x202;
    }
    if ((flags & CONTEXT_INTEGER) == CONTEXT_INTEGER) {
        f->rax = get64(c + 0x78);
        f->rcx = get64(c + 0x80);
        f->rdx = get64(c + 0x88);
        f->rbx = get64(c + 0x90);
        f->rbp = get64(c + 0xa0);
        f->rsi = get64(c + 0xa8);
        f->rdi = get64(c + 0xb0);
        f->r8 = get64(c + 0xb8);
        f->r9 = get64(c + 0xc0);
        f->r10 = get64(c + 0xc8);
        f->r11 = get64(c + 0xd0);
        f->r12 = get64(c + 0xd8);
        f->r13 = get64(c + 0xe0);
        f->r14 = get64(c + 0xe8);
        f->r15 = get64(c + 0xf0);
    }
    f->cs = USER_CS;
    f->ss = USER_SS;
    if ((flags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT) {
        uint8_t fx[512] __attribute__((aligned(16)));
        memcpy(fx, c + CTX_FLTSAVE, 512);
        uint32_t mxcsr = get32(c + CTX_MXCSR) & 0xffbf;
        put32(fx + 0x18, mxcsr);
        put32(fx + 0x1c, 0);
        __asm__ volatile ("fxrstor %0" : : "m"(fx));
    }
}

static void frame_to_context(const struct interrupt_frame *f, uint8_t *c) {
    memset(c, 0, CTX_SIZE);
    put32(c + CTX_FLAGS, CONTEXT_FULL | CONTEXT_SEGMENTS);
    put16(c + CTX_SEGCS, (uint16_t)USER_CS);
    put16(c + CTX_SEGDS, (uint16_t)USER_SS);
    put16(c + CTX_SEGES, (uint16_t)USER_SS);
    put16(c + CTX_SEGFS, (uint16_t)USER_SS);
    put16(c + CTX_SEGGS, (uint16_t)USER_SS);
    put16(c + CTX_SEGSS, (uint16_t)USER_SS);
    put32(c + CTX_EFLAGS, (uint32_t)f->rflags);
    put64(c + 0x78, f->rax);
    put64(c + 0x80, f->rcx);
    put64(c + 0x88, f->rdx);
    put64(c + 0x90, f->rbx);
    put64(c + CTX_RSP, f->rsp);
    put64(c + 0xa0, f->rbp);
    put64(c + 0xa8, f->rsi);
    put64(c + 0xb0, f->rdi);
    put64(c + 0xb8, f->r8);
    put64(c + 0xc0, f->r9);
    put64(c + 0xc8, f->r10);
    put64(c + 0xd0, f->r11);
    put64(c + 0xd8, f->r12);
    put64(c + 0xe0, f->r13);
    put64(c + 0xe8, f->r14);
    put64(c + 0xf0, f->r15);
    put64(c + CTX_RIP, f->rip);
    uint8_t fx[512] __attribute__((aligned(16)));
    __asm__ volatile ("fxsave %0" : "=m"(fx));
    memcpy(c + CTX_FLTSAVE, fx, 512);
    put32(c + CTX_MXCSR, get32(fx + 0x18));
}

/* NtContinue(context, alertable) */
ntstatus nt_NtContinue(struct interrupt_frame *f, const uint64_t *a) {
    uint8_t *c = kmalloc(CTX_SIZE);
    if (c == NULL) return STATUS_NO_MEMORY;
    if (!copy_from_user(c, a[0], CTX_SIZE)) {
        kfree(c);
        return STATUS_ACCESS_VIOLATION;
    }
    context_to_frame(c, f);
    kfree(c);
    thread_current()->nt_in_exception = 0;
    return NT_FRAME_SET;
}

/* NtContinueEx(context, *options) */
ntstatus nt_NtContinueEx(struct interrupt_frame *f, const uint64_t *a) {
    return nt_NtContinue(f, a);
}

/* NtGetContextThread(thread, context): solo el hilo actual. */
ntstatus nt_NtGetContextThread(struct interrupt_frame *f, const uint64_t *a) {
    if (a[0] != NT_CURRENT_THREAD && nt_handle_get(process_current(), a[0], NT_THREAD) != thread_current()->ntobj) {
        return STATUS_NOT_IMPLEMENTED;
    }
    uint8_t *c = kmalloc(CTX_SIZE);
    if (c == NULL) return STATUS_NO_MEMORY;
    uint32_t want;
    if (!get_user32(a[1] + CTX_FLAGS, &want)) {
        kfree(c);
        return STATUS_ACCESS_VIOLATION;
    }
    frame_to_context(f, c);
    put32(c + CTX_FLAGS, want);
    bool ok = copy_to_user(a[1] + 0x30, c + 0x30, CTX_SIZE - 0x30);
    kfree(c);
    return ok ? STATUS_SUCCESS : STATUS_ACCESS_VIOLATION;
}

/* NtSetContextThread(thread, context): solo el hilo actual. */
ntstatus nt_NtSetContextThread(struct interrupt_frame *f, const uint64_t *a) {
    if (a[0] != NT_CURRENT_THREAD && nt_handle_get(process_current(), a[0], NT_THREAD) != thread_current()->ntobj) {
        return STATUS_NOT_IMPLEMENTED;
    }
    uint64_t b[2] = { a[1], 0 };
    return nt_NtContinue(f, b);
}

/* --- Excepciones --- */

static const char *exception_name(uint32_t code) {
    switch (code) {
    case 0xc0000005: return "acceso a memoria no permitido";
    case 0xc0000094: return "division entre cero";
    case 0xc000001d: return "instruccion no valida";
    case 0x80000003: return "punto de parada";
    case 0xc00000fd: return "desbordamiento de pila";
    case 0xc0000409: return "error interno del programa (fast fail)";
    default: return "excepcion";
    }
}

/* Entrega una excepción al programa (KiUserExceptionDispatcher de ntdll):
 * en la pila del programa quedan el CONTEXT y el EXCEPTION_RECORD. Devuelve
 * false si no se pudo (y entonces hay que terminar el programa). */
static bool deliver(struct interrupt_frame *f, uint32_t code, uint64_t addr, uint32_t nparams,
                    const uint64_t *params) {
    struct process *p = process_current();
    static const char name[] = "KiUserExceptionDispatcher";
    const uint8_t *ntdll;
    size_t ntdll_size;
    if (!nt_cache_file(PE_SYSTEM_DIR "ntdll.dll", &ntdll, &ntdll_size)) return false;
    uint32_t rva = pe_export_rva(ntdll, ntdll_size, name);
    uint64_t ntdll_base = p->ntdll_base;
    if (rva == 0 || ntdll_base == 0) return false;
    uint8_t *buf = kzalloc(0x5c0);
    if (buf == NULL) return false;
    frame_to_context(f, buf);
    uint8_t *rec = buf + 0x4f0;
    put32(rec + 0x00, code);
    put64(rec + 0x10, addr);
    put32(rec + 0x18, nparams);
    for (uint32_t i = 0; i < nparams && i < 15; i++) put64(rec + 0x20 + i * 8, params[i]);
    /* Marco de máquina tras el registro: rip, cs, eflags, rsp, ss. */
    put64(buf + 0x590, f->rip);
    put64(buf + 0x598, USER_CS);
    put64(buf + 0x5a0, f->rflags);
    put64(buf + 0x5a8, f->rsp);
    put64(buf + 0x5b0, USER_SS);
    uint64_t sp = ((f->rsp - 0x5c0) & ~15ull);
    bool ok = copy_to_user(sp, buf, 0x5c0);
    kfree(buf);
    if (!ok) return false;
    f->rsp = sp;
    f->rip = ntdll_base + rva;
    f->rflags &= ~0x100ull; /* Sin paso a paso. */
    return true;
}

bool nt_exception(struct interrupt_frame *f, uint64_t vector, uint64_t cr2) {
    uint32_t code;
    uint64_t params[2];
    uint32_t nparams = 0;
    uint64_t addr = f->rip;
    switch (vector) {
    case 0:  code = 0xc0000094; break;          /* STATUS_INTEGER_DIVIDE_BY_ZERO */
    case 3:                                     /* int3: ya pasó la instrucción. */
        code = 0x80000003;
        f->rip--;
        addr = f->rip;
        nparams = 1;
        params[0] = 0;
        break;
    case 6:  code = 0xc000001d; break;          /* STATUS_ILLEGAL_INSTRUCTION */
    case 13:
        code = 0xc0000005;
        nparams = 2;
        params[0] = 0;
        params[1] = 0xffffffffffffffffull;
        break;
    case 14:
        code = 0xc0000005;
        nparams = 2;
        params[0] = (f->error_code & 0x10) ? 8 : (f->error_code & 2) ? 1 : 0;
        params[1] = cr2;
        break;
    case 16:
    case 19: code = 0xc00002b5; break;          /* STATUS_FLOAT_MULTIPLE_TRAPS */
    case 17: code = 0x80000002; break;          /* STATUS_DATATYPE_MISALIGNMENT */
    default: return false;
    }
    /* Una falla dentro del propio despachador sería un bucle: se termina. */
    struct thread *t = thread_current();
    if (nt_trace) {
        kprintf("[nt] excepcion %08x en %016lx (direccion %016lx)\n", code, addr, cr2);
    }
    if (t->nt_in_exception > 8) {
        kprintf("\nEl programa '%s' fue detenido: %s (%08x) en %016lx, dentro de otra excepcion\n",
                process_current()->name, exception_name(code), code, addr);
        return false;
    }
    t->nt_in_exception++;
    bool ok = deliver(f, code, addr, nparams, params);
    if (!ok) {
        kprintf("\nEl programa '%s' fue detenido: %s (%08x) en %016lx\n",
                process_current()->name, exception_name(code), code, addr);
    }
    return ok;
}

/* NtRaiseException(record, context, first_chance): ntdll la llama si nadie
 * atendió la excepción (o si hay depurador, que en MONE no hay). */
ntstatus nt_NtRaiseException(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    uint32_t code = 0;
    uint64_t addr = 0;
    get_user32(a[0], &code);
    get_user64(a[0] + 0x10, &addr);
    if (a[2]) {
        /* Primera oportunidad sin depurador: se reintenta en modo usuario. */
        uint8_t *c = kmalloc(CTX_SIZE);
        if (c == NULL) return STATUS_NO_MEMORY;
        bool ok = copy_from_user(c, a[1], CTX_SIZE);
        if (ok) context_to_frame(c, f);
        kfree(c);
        if (!ok) return STATUS_ACCESS_VIOLATION;
        uint64_t params[15];
        uint32_t n = 0;
        get_user32(a[0] + 0x18, &n);
        if (n > 15) n = 15;
        copy_from_user(params, a[0] + 0x20, n * 8);
        if (deliver(f, code, addr, n, params)) return NT_FRAME_SET;
    }
    kprintf("\nEl programa '%s' fue detenido: %s (%08x) en %016lx\n",
            process_current()->name, exception_name(code), code, addr);
    process_current()->nt_exit_status = code;
    process_exit((int)code);
}

/* --- Información del proceso y del hilo --- */

static ntstatus put_info(uint64_t buf, uint64_t len, uint64_t ret_len, const void *data, size_t n) {
    len = (uint32_t)len; /* ULONG: los bits altos pueden traer basura. */
    if (ret_len != 0) put_user32(ret_len, (uint32_t)n);
    if (len < n) return STATUS_INFO_LENGTH_MISMATCH;
    return copy_to_user(buf, data, n) ? STATUS_SUCCESS : STATUS_ACCESS_VIOLATION;
}

/* NtQueryInformationProcess(handle, class, buffer, length, *ret_len) */
ntstatus nt_NtQueryInformationProcess(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct process *cur = process_current();
    struct nt_process_obj *po = (struct nt_process_obj *)nt_handle_get(cur, a[0], NT_PROCESS);
    if (po == NULL) return STATUS_INVALID_HANDLE;
    struct process *p = po->p;
    uint8_t b[0x40];
    memset(b, 0, sizeof(b));
    uint32_t cls = (uint32_t)a[1];
    switch (cls) {
    case 0: /* ProcessBasicInformation */
        put32(b, p->state == PROCESS_EXITED ? (uint32_t)p->exit_code : STATUS_PENDING);
        put64(b + 0x08, p->peb);
        put64(b + 0x10, 1);
        put32(b + 0x18, 8);
        put64(b + 0x20, (uint64_t)p->pid);
        return put_info(a[2], a[3], a[4], b, 0x30);
    case 7:  /* ProcessDebugPort */
    case 26: /* ProcessWow64Information */
        return put_info(a[2], a[3], a[4], b, 8);
    case 12: /* ProcessDefaultHardErrorMode */
        put32(b, 1);
        return put_info(a[2], a[3], a[4], b, 4);
    case 30: /* ProcessDebugObjectHandle */
        return STATUS_PORT_NOT_SET;
    case 31: /* ProcessDebugFlags: sin depurador */
        put32(b, 1);
        return put_info(a[2], a[3], a[4], b, 4);
    case 34: /* ProcessExecuteFlags: protección de ejecución (NX) activa */
        put32(b, 0x2 | 0x8);
        return put_info(a[2], a[3], a[4], b, 4);
    case 36: { /* ProcessCookie: secreto con el que ntdll cifra punteros
               * (EncodePointer). Debe ser imposible de adivinar. */
        if (p->cookie == 0) {
            uint32_t c = 0;
            while (c == 0) random_bytes(&c, sizeof(c));
            p->cookie = c;
        }
        put32(b, p->cookie);
        return put_info(a[2], a[3], a[4], b, 4);
    }
    case 21: /* ProcessAffinityMask: los programas corren en un procesador. */
        put64(b, 1);
        return put_info(a[2], a[3], a[4], b, 8);
    case 37: /* ProcessImageInformation */
        return put_info(a[2], a[3], a[4], p->image_info, 0x40);
    case 27: /* ProcessImageFileName */
    case 43: { /* ProcessImageFileNameWin32 */
        uint16_t name[300];
        uint64_t pp = 0;
        uint16_t len = 0;
        uint64_t text = 0;
        if (!uvm_read(p, p->peb + PEB_PROCESS_PARAMETERS, &pp, 8)
            || !uvm_read(p, pp + PP_IMAGE_PATH, &len, 2) || !uvm_read(p, pp + PP_IMAGE_PATH + 8, &text, 8)) {
            return STATUS_UNSUCCESSFUL;
        }
        if (len > 590) len = 590;
        size_t off = 0;
        if (cls == 27) {
            const char *dev = "\\Device\\HarddiskVolume1";
            for (; dev[off] != '\0'; off++) name[off] = (uint16_t)dev[off];
            uvm_read(p, text + 4, name + off, len > 4 ? len - 4 : 0); /* Sin "C:" */
            name[off + (len > 4 ? len - 4 : 0) / 2] = 0;
        } else {
            uvm_read(p, text, name, len);
            name[len / 2] = 0;
        }
        return nt_put_unicode_result(name, a[2], a[3], a[4], false);
    }
    default:
        kprintf("MONE: NtQueryInformationProcess clase %u no soportada\n", cls);
        return STATUS_INVALID_INFO_CLASS;
    }
}

/* NtSetInformationProcess: se aceptan los ajustes que no cambian nada aquí. */
ntstatus nt_NtSetInformationProcess(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    if (nt_handle_get(process_current(), a[0], NT_PROCESS) == NULL) return STATUS_INVALID_HANDLE;
    switch ((uint32_t)a[1]) {
    case 12: /* ProcessDefaultHardErrorMode */
    case 34: /* ProcessExecuteFlags */
    case 35: /* ProcessTlsInformation (un solo hilo: nada que actualizar) */
    case 40: /* ProcessInstrumentationCallback */
    case 52: /* ProcessMitigationPolicy */
    case 60: /* ProcessManageWritesToExecutableMemory */
        return STATUS_SUCCESS;
    default:
        kprintf("MONE: NtSetInformationProcess clase %u no soportada\n", (uint32_t)a[1]);
        return STATUS_INVALID_INFO_CLASS;
    }
}

static struct nt_thread *thread_obj(uint64_t handle) {
    struct process *p = process_current();
    if (handle == NT_CURRENT_THREAD) return (struct nt_thread *)nt_thread_object(thread_current());
    return (struct nt_thread *)nt_handle_get(p, handle, NT_THREAD);
}

/* NtQueryInformationThread(handle, class, buffer, length, *ret_len) */
ntstatus nt_NtQueryInformationThread(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct nt_thread *t = thread_obj(a[0]);
    if (t == NULL) return STATUS_INVALID_HANDLE;
    uint8_t b[0x30];
    memset(b, 0, sizeof(b));
    switch ((uint32_t)a[1]) {
    case 0: /* ThreadBasicInformation */
        put32(b, t->exited ? t->exit_status : STATUS_PENDING);
        put64(b + 0x08, t->teb);
        put64(b + 0x10, (uint64_t)t->process->pid);
        put64(b + 0x18, (uint64_t)t->tid);
        put64(b + 0x20, 1);
        put32(b + 0x28, 8);
        put32(b + 0x2c, 8);
        return put_info(a[2], a[3], a[4], b, 0x30);
    case 9:  /* ThreadQuerySetWin32StartAddress */
        put64(b, t->start != 0 ? t->start : get64(t->process->image_info));
        return put_info(a[2], a[3], a[4], b, 8);
    case 12: /* ThreadAmILastThread */
        put32(b, t->process->live_threads <= 1);
        return put_info(a[2], a[3], a[4], b, 4);
    case 20: /* ThreadIsTerminated */
        put32(b, t->exited);
        return put_info(a[2], a[3], a[4], b, 4);
    default:
        kprintf("MONE: NtQueryInformationThread clase %u no soportada\n", (uint32_t)a[1]);
        return STATUS_INVALID_INFO_CLASS;
    }
}

/* NtSetInformationThread: prioridad, nombre, ocultar del depurador... se aceptan. */
ntstatus nt_NtSetInformationThread(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    if (thread_obj(a[0]) == NULL) return STATUS_INVALID_HANDLE;
    return STATUS_SUCCESS;
}

/* NtGetCurrentProcessorNumber() */
ntstatus nt_NtGetCurrentProcessorNumber(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    (void)a;
    return 0;
}

/* NtOpenProcess(*handle, access, attr, client_id): solo el propio proceso. */
ntstatus nt_NtOpenProcess(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct process *p = process_current();
    uint64_t pid;
    if (!get_user64(a[3], &pid)) return STATUS_ACCESS_VIOLATION;
    if (pid != (uint64_t)p->pid) return STATUS_INVALID_CID;
    return nt_return_handle(p, p->self, a[0]);
}

/* NtGetNextThread(process, thread, access, attributes, flags, *handle) */
ntstatus nt_NtGetNextThread(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct process *p = process_current();
    if (nt_handle_get(p, a[0], NT_PROCESS) != p->self) return STATUS_NOT_IMPLEMENTED;
    struct ntobj *prev = a[1] != 0 ? nt_handle_get(p, a[1], NT_THREAD) : NULL;
    if (a[1] != 0 && prev == NULL) return STATUS_INVALID_HANDLE;
    bool passed = prev == NULL;
    struct ntobj *found = NULL;
    ntstatus st = STATUS_NO_MORE_ENTRIES;
    uint64_t flags = sched_lock();
    for (struct thread *t = sched_threads(); t != NULL; t = t->next) {
        if (t->process != p || t->state == THREAD_DEAD) continue;
        struct ntobj *o = nt_thread_object(t);
        if (o == NULL) {
            st = STATUS_NO_MEMORY;
            break;
        }
        if (passed) {
            found = o;
            ntobj_ref(o);
            break;
        }
        if (o == prev) passed = true;
    }
    sched_unlock(flags);
    if (found == NULL) return st;
    st = nt_return_handle(p, found, a[5]);
    ntobj_unref(found);
    return st;
}

/* --- Crear otro programa (CreateProcess) --- */

#define CHILD_STRING_MAX 32768  /* Caracteres de la línea de comandos y demás. */
#define CHILD_ENV_MAX    (64 * 1024)

/* Copia un UNICODE_STRING del bloque de parámetros del padre (terminado en 0). */
static uint16_t *read_param_string(uint64_t field, uint64_t base, bool normalized) {
    uint16_t len;
    uint64_t buf;
    if (!copy_from_user(&len, field, 2) || !get_user64(field + 8, &buf) || buf == 0) return NULL;
    if (!normalized) buf += base;
    size_t n = len / 2;
    if (n > CHILD_STRING_MAX) n = CHILD_STRING_MAX;
    uint16_t *s = kmalloc((n + 1) * 2);
    if (s == NULL) return NULL;
    if (!copy_from_user(s, buf, n * 2)) {
        kfree(s);
        return NULL;
    }
    s[n] = 0;
    return s;
}

/* Copia el bloque de variables de entorno del padre y se asegura de que
 * termine en dos ceros. */
static uint16_t *read_param_env(uint64_t pp, uint64_t base, bool normalized, size_t *bytes) {
    uint64_t env, size;
    if (!get_user64(pp + PP_ENVIRONMENT, &env) || env == 0) return NULL;
    if (!normalized && env < base) env += base;
    if (!get_user64(pp + PP_ENVIRONMENT_SIZE, &size) || size == 0 || size > CHILD_ENV_MAX) size = CHILD_ENV_MAX;
    size &= ~1ull;
    uint16_t *e = kmalloc(size + 4);
    if (e == NULL) return NULL;
    /* Se lee de a poco: el bloque puede terminar antes del final de la memoria. */
    size_t got = 0;
    while (got < size) {
        size_t chunk = size - got < 512 ? size - got : 512;
        if (!copy_from_user((uint8_t *)e + got, env + got, chunk)) break;
        got += chunk;
    }
    size_t n = got / 2, end = 0;
    for (size_t i = 0; i + 1 < n; i++) {
        if (e[i] == 0 && e[i + 1] == 0) {
            end = i + 2;
            break;
        }
    }
    if (end == 0) {
        e[n] = 0;
        e[n + 1] = 0;
        end = n + 2;
    }
    *bytes = end * 2;
    return e;
}

/* NtCreateUserProcess(*process, *thread, process_access, thread_access,
 *     process_attr, thread_attr, process_flags, thread_flags, params,
 *     create_info, attr_list) */
ntstatus nt_NtCreateUserProcess(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct process *parent = process_current();
    uint64_t list = a[10], pp = a[8];
    if (list == 0 || pp == 0) return STATUS_INVALID_PARAMETER;
    /* Un programa no puede llenar la PC de procesos (por ejemplo, un hijo
     * que abre otro hijo sin fin). */
    int running = 0;
    for (struct process *q = process_list(); q != NULL; q = q->next) {
        if (q->state != PROCESS_EXITED) running++;
    }
    if (running >= NT_MAX_PROCESSES) return STATUS_INSUFFICIENT_RESOURCES;

    /* Atributos: el nombre del programa (entrada) y dónde devolver su id e
     * información (salida). */
    uint64_t total, client_id_out = 0, client_id_size = 0, image_info_out = 0, image_info_size = 0;
    char *nt_name = kzalloc(1024);
    char *path = kzalloc(256);
    uint16_t *wname = kzalloc(520 + 2);
    struct nt_spawn_opts o;
    memset(&o, 0, sizeof(o));
    uint16_t *strs[3] = { NULL, NULL, NULL };
    uint16_t *env = NULL;
    void *data = NULL;
    size_t size = 0;
    struct process *child = NULL;
    ntstatus st = STATUS_SUCCESS;
    if (nt_name == NULL || path == NULL || wname == NULL) {
        st = STATUS_NO_MEMORY;
        goto out;
    }
    if (!get_user64(list, &total)) {
        st = STATUS_ACCESS_VIOLATION;
        goto out;
    }
    uint64_t count = total >= 8 ? (total - 8) / 32 : 0;
    if (count > 16) count = 16;
    bool have_name = false;
    for (uint64_t i = 0; i < count; i++) {
        uint64_t e[4]; /* Attribute, Size, ValuePtr, ReturnLength */
        if (!copy_from_user(e, list + 8 + i * 32, sizeof(e))) {
            st = STATUS_ACCESS_VIOLATION;
            goto out;
        }
        if (e[0] == 0x20005) {        /* PS_ATTRIBUTE_IMAGE_NAME */
            size_t n = e[1] > 520 ? 520 : e[1] & ~1ull;
            if (!copy_from_user(wname, e[2], n)) {
                st = STATUS_ACCESS_VIOLATION;
                goto out;
            }
            wname[n / 2] = 0;
            utf16_to_utf8(wname, n / 2, nt_name, 1024);
            have_name = true;
        } else if (e[0] == 0x10003) { /* PS_ATTRIBUTE_CLIENT_ID */
            client_id_out = e[2];
            client_id_size = e[1];
        } else if (e[0] == 6) {       /* PS_ATTRIBUTE_IMAGE_INFO */
            image_info_out = e[2];
            image_info_size = e[1];
        }
    }
    if (!have_name) {
        st = STATUS_INVALID_PARAMETER;
        goto out;
    }

    /* El archivo del programa. */
    if (nt_path_to_mone(nt_name, path, 256) != NT_PATH_FILE) {
        st = STATUS_OBJECT_PATH_NOT_FOUND;
        goto out;
    }
    struct vfs_entry ve;
    if (!vfs_stat(path, &ve) || ve.is_dir) {
        st = STATUS_OBJECT_NAME_NOT_FOUND;
        goto out;
    }
    if (!vfs_read_all(path, &data, &size)) {
        st = STATUS_NO_MEMORY;
        goto out;
    }
    if (!pe_is_pe(data, size)) {
        st = STATUS_INVALID_IMAGE_NOT_MZ; /* kernelbase prueba entonces .bat o .com. */
        goto out;
    }

    /* Parámetros que eligió el padre. */
    uint32_t pflags = 0;
    if (!get_user32(pp + PP_FLAGS, &pflags)) {
        st = STATUS_ACCESS_VIOLATION;
        goto out;
    }
    bool normalized = (pflags & 1) != 0;
    o.curdir = strs[0] = read_param_string(pp + PP_CURDIR, pp, normalized);
    o.cmdline = strs[1] = read_param_string(pp + PP_COMMAND_LINE, pp, normalized);
    o.title = strs[2] = read_param_string(pp + PP_WINDOW_TITLE, pp, normalized);
    o.env = env = read_param_env(pp, pp, normalized, &o.env_bytes);
    for (int i = 0; i < 3; i++) {
        uint64_t h = 0;
        get_user64(pp + PP_STDIN + i * 8, &h);
        struct ntobj *obj = h != 0 ? nt_handle_get(parent, h, NT_FILE) : NULL;
        o.std[i] = obj;
    }
    o.suspended = ((uint32_t)a[7] & 1) != 0; /* THREAD_CREATE_FLAGS_CREATE_SUSPENDED */

    /* Nombre del proceso: el del archivo sin carpeta ni extensión. */
    const char *b = path;
    for (const char *c = path; *c != '\0'; c++) {
        if (*c == '/') b = c + 1;
    }
    char pname[32];
    size_t n = 0;
    for (; b[n] != '\0' && b[n] != '.' && n + 1 < sizeof(pname); n++) pname[n] = b[n];
    pname[n] = '\0';

    /* El hijo se crea en su propio espacio; el padre sigue en el suyo. */
    child = nt_spawn_ex(pname, path, data, size, &o);
    if (child == NULL) {
        st = STATUS_INVALID_IMAGE_FORMAT;
        goto out;
    }
    struct ntobj *thread_obj_child = nt_thread_object(child->thread);
    uint64_t hproc = 0, hthread = 0;
    st = nt_handle_new(parent, child->self, &hproc);
    if (st == STATUS_SUCCESS && thread_obj_child != NULL) st = nt_handle_new(parent, thread_obj_child, &hthread);
    else if (st == STATUS_SUCCESS) st = STATUS_NO_MEMORY;
    if (st != STATUS_SUCCESS || !put_user64(a[0], hproc) || !put_user64(a[1], hthread)) {
        /* El hijo no llega a correr: se le pide terminar antes de empezar. */
        if (hproc != 0) nt_handle_close(parent, hproc);
        if (hthread != 0) nt_handle_close(parent, hthread);
        child->thread->kill_pending = true;
        child->thread->kill_code = -1;
        thread_wake(child->thread);
        if (st == STATUS_SUCCESS) st = STATUS_ACCESS_VIOLATION;
        goto out;
    }
    if (client_id_out != 0) {
        uint64_t cid[2] = { (uint64_t)child->pid, (uint64_t)child->thread->id };
        copy_to_user(client_id_out, cid, client_id_size < 16 ? client_id_size : 16);
    }
    if (image_info_out != 0) {
        copy_to_user(image_info_out, child->image_info, image_info_size < 0x40 ? image_info_size : 0x40);
    }
out:
    for (int i = 0; i < 3; i++) kfree(strs[i]);
    kfree(env);
    kfree(data);
    kfree(nt_name);
    kfree(path);
    kfree(wname);
    return st;
}
