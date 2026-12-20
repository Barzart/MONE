/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Llamadas varias de Windows: información del sistema, hora, idioma y
 * tablas de idioma (NLS), registro y permisos (tokens).
 *
 * MONE todavía no tiene registro: las claves no existen y los programas
 * usan sus valores por omisión. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "console.h"
#include "heap.h"
#include "nt.h"
#include "ntsection.h"
#include "pe.h"
#include "pmm.h"
#include "process.h"
#include "random.h"
#include "sched.h"
#include "timer.h"
#include "usercopy.h"

void *memcpy(void *dest, const void *src, size_t n);
void *memset(void *dest, int c, size_t n);

#define STATUS_PROCESS_NOT_IN_JOB 0x00000123u
#define MONE_LCID 0x080a /* Español (México). */

static void put16(uint8_t *b, uint16_t v) { memcpy(b, &v, 2); }
static void put32(uint8_t *b, uint32_t v) { memcpy(b, &v, 4); }
static void put64(uint8_t *b, uint64_t v) { memcpy(b, &v, 8); }

static ntstatus put_info(uint64_t buf, uint64_t len, uint64_t ret_len, const void *data, size_t n) {
    len = (uint32_t)len; /* ULONG: los bits altos pueden traer basura. */
    if (ret_len != 0) put_user32(ret_len, (uint32_t)n);
    if (len < n) return STATUS_INFO_LENGTH_MISMATCH;
    return copy_to_user(buf, data, n) ? STATUS_SUCCESS : STATUS_ACCESS_VIOLATION;
}

/* --- Sistema --- */

static void basic_information(uint8_t *b) {
    put32(b + 0x04, 100000);                      /* TimerResolution (100 ns): 10 ms */
    put32(b + 0x08, PAGE_SIZE);
    put32(b + 0x0c, (uint32_t)pmm_total_pages());
    put32(b + 0x10, 1);
    put32(b + 0x14, (uint32_t)pmm_total_pages());
    put32(b + 0x18, (uint32_t)NT_ALLOC_GRANULARITY);
    put64(b + 0x20, NT_USER_MIN);
    put64(b + 0x28, NT_USER_MAX - 1);
    put64(b + 0x30, 1);                           /* Procesadores activos (máscara) */
    b[0x38] = 1;                                  /* NumberOfProcessors */
}

static void cpu_information(uint8_t *b) {
    uint32_t a, bx, c, d;
    __asm__ volatile ("cpuid" : "=a"(a), "=b"(bx), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    uint32_t family = (a >> 8) & 0xf, model = (a >> 4) & 0xf;
    if (family == 0xf) family += (a >> 20) & 0xff;
    if (family >= 6) model |= ((a >> 16) & 0xf) << 4;
    put16(b + 0x0, 9);                            /* PROCESSOR_ARCHITECTURE_AMD64 */
    put16(b + 0x2, (uint16_t)family);
    put16(b + 0x4, (uint16_t)((model << 8) | (a & 0xf)));
    put16(b + 0x6, 1);
    put32(b + 0x8, 0);
}

/* NtQuerySystemInformation(class, buffer, length, *ret_len) */
ntstatus nt_NtQuerySystemInformation(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    uint8_t b[0x40];
    memset(b, 0, sizeof(b));
    uint32_t cls = (uint32_t)a[0];
    switch (cls) {
    case 0:   /* SystemBasicInformation */
    case 62:  /* SystemEmulationBasicInformation */
        basic_information(b);
        return put_info(a[1], a[2], a[3], b, 0x40);
    case 1:   /* SystemCpuInformation */
    case 63:  /* SystemEmulationProcessorInformation */
        cpu_information(b);
        return put_info(a[1], a[2], a[3], b, 0xc);
    case 2: { /* SystemPerformanceInformation: casi todo a cero */
        uint8_t *big = kzalloc(0x158);
        if (big == NULL) return STATUS_NO_MEMORY;
        put64(big + 0x08, pmm_free_pages());      /* AvailablePages */
        ntstatus st = put_info(a[1], a[2], a[3], big, 0x158);
        kfree(big);
        return st;
    }
    case 3: { /* SystemTimeOfDayInformation */
        uint64_t now = nt_system_time();
        put64(b + 0x00, now - timer_ticks() * (10000000 / TIMER_HZ)); /* BootTime */
        put64(b + 0x08, now);
        return put_info(a[1], a[2], a[3], b, 0x30);
    }
    case 23: { /* SystemInterruptInformation: Wine (cryptbase) lo usa como fuente
                * de números aleatorios, así que se llena con el generador del kernel. */
        uint32_t len = (uint32_t)a[2];
        if (len == 0 || len > 0x1000) return STATUS_INFO_LENGTH_MISMATCH;
        uint8_t *rnd = kmalloc(len);
        if (rnd == NULL) return STATUS_NO_MEMORY;
        random_bytes(rnd, len);
        ntstatus st = put_info(a[1], a[2], a[3], rnd, len);
        memset(rnd, 0, len);
        kfree(rnd);
        return st;
    }
    case 0x25: /* SystemRegistryQuotaInformation */
        return put_info(a[1], a[2], a[3], b, 0xc);
    case 0x2c: /* SystemCurrentTimeZoneInformation (0x2c = 44): UTC */
    case 0x66: { /* SystemDynamicTimeZoneInformation */
        uint8_t *tz = kzalloc(0x1b0);
        if (tz == NULL) return STATUS_NO_MEMORY;
        const char *name = "UTC";
        for (int i = 0; name[i] != '\0'; i++) {
            put16(tz + 4 + i * 2, (uint16_t)name[i]);
            put16(tz + 0x58 + i * 2, (uint16_t)name[i]);
        }
        ntstatus st = put_info(a[1], a[2], a[3], tz, cls == 0x2c ? 0xac : 0x1b0);
        kfree(tz);
        return st;
    }
    case 1000: { /* SystemWineVersionInformation: "versión\0compilación\0sistema\0versión" */
        static const char v[] = "11.0\0wine-11.0\0MONE\0etapa-6";
        if (a[3] != 0) put_user32(a[3], sizeof(v));
        if (a[2] < sizeof(v)) return STATUS_INFO_LENGTH_MISMATCH;
        return copy_to_user(a[1], v, sizeof(v)) ? STATUS_SUCCESS : STATUS_ACCESS_VIOLATION;
    }
    case 0x5e: /* SystemFirmwareTableInformation */
        return STATUS_NOT_SUPPORTED;
    case 0x67: /* SystemCodeIntegrityInformation: { Length, CodeIntegrityOptions } */
        put32(b, 8);
        return put_info(a[1], a[2], a[3], b, 8);
    case 0x4a: /* SystemRecommendedSharedDataAlignment */
        put32(b, 64);
        return put_info(a[1], a[2], a[3], b, 4);
    case 0x49: /* SystemLogicalProcessorInformation: un núcleo. */
        put64(b + 0x00, 1);                       /* ProcessorMask */
        put32(b + 0x08, 0);                       /* RelationProcessorCore */
        b[0x10] = 0;                              /* Flags */
        return put_info(a[1], a[2], a[3], b, 0x20);
    default:
        kprintf("MONE: NtQuerySystemInformation clase %u no soportada\n", cls);
        return STATUS_INVALID_INFO_CLASS;
    }
}

/* NtQuerySystemInformationEx(class, query, query_len, buffer, length, *ret_len) */
ntstatus nt_NtQuerySystemInformationEx(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    uint32_t cls = (uint32_t)a[0];
    if (cls == 0x6b) { /* SystemLogicalProcessorInformationEx: un núcleo, un paquete. */
        uint8_t b[0x30 + 0x30];
        memset(b, 0, sizeof(b));
        /* RelationProcessorCore */
        put32(b + 0x00, 0);
        put32(b + 0x04, 0x30);
        put16(b + 0x08 + 0x16, 1);                /* GroupCount */
        put64(b + 0x08 + 0x18, 1);                /* Mask */
        /* RelationProcessorPackage */
        put32(b + 0x30, 3);
        put32(b + 0x34, 0x30);
        put16(b + 0x38 + 0x16, 1);
        put64(b + 0x38 + 0x18, 1);
        return put_info(a[3], a[4], a[5], b, sizeof(b));
    }
    kprintf("MONE: NtQuerySystemInformationEx clase %u no soportada\n", cls);
    return STATUS_INVALID_INFO_CLASS;
}

/* NtQuerySystemTime(*time) */
ntstatus nt_NtQuerySystemTime(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    return put_user64(a[0], nt_system_time()) ? STATUS_SUCCESS : STATUS_ACCESS_VIOLATION;
}

/* NtQueryPerformanceCounter(*counter, *frequency): en unidades de 100 ns. */
ntstatus nt_NtQueryPerformanceCounter(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    if (!put_user64(a[0], timer_ticks() * (10000000 / TIMER_HZ))) return STATUS_ACCESS_VIOLATION;
    if (a[1] != 0 && !put_user64(a[1], 10000000)) return STATUS_ACCESS_VIOLATION;
    return STATUS_SUCCESS;
}

/* NtQueryTimerResolution(*min, *max, *current) */
ntstatus nt_NtQueryTimerResolution(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    if (!put_user32(a[0], 156250) || !put_user32(a[1], 100000) || !put_user32(a[2], 100000)) {
        return STATUS_ACCESS_VIOLATION;
    }
    return STATUS_SUCCESS;
}

/* NtSetTimerResolution(resolution, set, *current) */
ntstatus nt_NtSetTimerResolution(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    return put_user32(a[2], 100000) ? STATUS_SUCCESS : STATUS_ACCESS_VIOLATION;
}

static uint64_t next_luid = 0x1000;

/* NtAllocateLocallyUniqueId(*luid) */
ntstatus nt_NtAllocateLocallyUniqueId(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    uint64_t v = __atomic_add_fetch(&next_luid, 1, __ATOMIC_SEQ_CST);
    return put_user64(a[0], v) ? STATUS_SUCCESS : STATUS_ACCESS_VIOLATION;
}

/* NtAllocateUuids(*time, *range, *sequence, *seed) */
ntstatus nt_NtAllocateUuids(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    if (!put_user64(a[0], nt_system_time()) || !put_user32(a[1], 1) || !put_user32(a[2], 0)) {
        return STATUS_ACCESS_VIOLATION;
    }
    if (a[3] != 0) {
        uint8_t seed[6] = { 0x02, 'M', 'O', 'N', 'E', 0x01 };
        if (!copy_to_user(a[3], seed, 6)) return STATUS_ACCESS_VIOLATION;
    }
    return STATUS_SUCCESS;
}

ntstatus nt_NtTestAlert(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    (void)a;
    return STATUS_SUCCESS;
}

ntstatus nt_NtIsProcessInJob(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    (void)a;
    return STATUS_PROCESS_NOT_IN_JOB;
}

ntstatus nt_NtSetThreadExecutionState(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    if (a[1] != 0) put_user32(a[1], 0);
    return STATUS_SUCCESS;
}

ntstatus nt_NtTraceControl(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    (void)a;
    return STATUS_NOT_SUPPORTED;
}

ntstatus nt_NtQueryLicenseValue(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    (void)a;
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

/* --- Idioma --- */

ntstatus nt_NtQueryDefaultLocale(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    return put_user32(a[1], MONE_LCID) ? STATUS_SUCCESS : STATUS_ACCESS_VIOLATION;
}

ntstatus nt_NtSetDefaultLocale(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    (void)a;
    return STATUS_SUCCESS;
}

static ntstatus put_langid(uint64_t addr) {
    uint16_t lang = MONE_LCID;
    return copy_to_user(addr, &lang, 2) ? STATUS_SUCCESS : STATUS_ACCESS_VIOLATION;
}

ntstatus nt_NtQueryDefaultUILanguage(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    return put_langid(a[0]);
}

ntstatus nt_NtQueryInstallUILanguage(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    return put_langid(a[0]);
}

ntstatus nt_NtSetDefaultUILanguage(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    (void)a;
    return STATUS_SUCCESS;
}

/* Proyecta un archivo de /sistema/nls en el proceso, de solo lectura. */
static ntstatus map_nls(const char *name, uint64_t ptr_out, uint64_t size_out, bool size_is_large) {
    char path[64];
    const char *dir = PE_SYSTEM_DIR "nls/";
    size_t n = 0;
    for (const char *c = dir; *c != '\0'; c++) path[n++] = *c;
    for (const char *c = name; *c != '\0' && n + 1 < sizeof(path); c++) path[n++] = *c;
    path[n] = '\0';
    const uint8_t *data;
    size_t size;
    if (!nt_cache_file(path, &data, &size)) return STATUS_OBJECT_NAME_NOT_FOUND;
    struct process *p = process_current();
    struct uvm_region *r = uvm_reserve(p, 0, size, MEM_MAPPED, PAGE_READONLY, false);
    if (r == NULL) return STATUS_NO_MEMORY;
    if (uvm_commit(p, r->base, r->size, PAGE_READONLY) != STATUS_SUCCESS) {
        uvm_release(p, r);
        return STATUS_NO_MEMORY;
    }
    uvm_write(p, r->base, data, size);
    if (!put_user64(ptr_out, r->base)) return STATUS_ACCESS_VIOLATION;
    if (size_out != 0) {
        bool ok = size_is_large ? put_user64(size_out, size) : put_user64(size_out, size);
        if (!ok) return STATUS_ACCESS_VIOLATION;
    }
    return STATUS_SUCCESS;
}

/* NtInitializeNlsFiles(*ptr, *lcid, *size) */
ntstatus nt_NtInitializeNlsFiles(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    if (a[1] != 0 && !put_user32(a[1], MONE_LCID)) return STATUS_ACCESS_VIOLATION;
    return map_nls("locale.nls", a[0], a[2], true);
}

/* NtGetNlsSectionPtr(type, id, unknown, *ptr, *size) */
ntstatus nt_NtGetNlsSectionPtr(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    char name[32];
    uint32_t type = (uint32_t)a[0], id = (uint32_t)a[1];
    switch (type) {
    case 9:  /* NLS_SECTION_SORTKEYS */
        memcpy(name, "sortdefault.nls", 16);
        break;
    case 10: /* NLS_SECTION_CASEMAP */
        memcpy(name, "l_intl.nls", 11);
        break;
    case 11: { /* NLS_SECTION_CODEPAGE: c_NNN.nls */
        char digits[12];
        int nd = 0;
        uint32_t v = id;
        do {
            digits[nd++] = (char)('0' + v % 10);
            v /= 10;
        } while (v != 0);
        while (nd < 3) digits[nd++] = '0';
        size_t n = 0;
        name[n++] = 'c';
        name[n++] = '_';
        while (nd > 0) name[n++] = digits[--nd];
        memcpy(name + n, ".nls", 5);
        break;
    }
    case 12: /* NLS_SECTION_NORMALIZE */
        switch (id) {
        case 1:  memcpy(name, "normnfc.nls", 12); break;
        case 2:  memcpy(name, "normnfd.nls", 12); break;
        case 5:  memcpy(name, "normnfkc.nls", 13); break;
        case 6:  memcpy(name, "normnfkd.nls", 13); break;
        case 13: memcpy(name, "normidna.nls", 13); break;
        default: return STATUS_OBJECT_NAME_NOT_FOUND;
        }
        break;
    default:
        return STATUS_INVALID_PARAMETER;
    }
    return map_nls(name, a[3], a[4], true);
}



/* --- Directorios de objetos (\KnownDlls...) --- */

/* Solo existe \DosDevices (o \??), donde están las letras de unidad: lo
 * usa GetLogicalDrives para saber qué unidades hay. MONE tiene una, C:,
 * que es la raíz de sus archivos. */
static bool same_ci(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        char x = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char y = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (x != y) return false;
    }
    return *a == *b;
}

/* NtOpenDirectoryObject(*handle, access, attributes) */
ntstatus nt_NtOpenDirectoryObject(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    char name[64];
    if (nt_get_object_name(a[2], name, sizeof(name)) != STATUS_SUCCESS) return STATUS_OBJECT_NAME_NOT_FOUND;
    if (!same_ci(name, "\\DosDevices") && !same_ci(name, "\\??") && !same_ci(name, "\\GLOBAL??")) {
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    struct ntobj *o = kzalloc(sizeof(*o));
    if (o == NULL) return STATUS_NO_MEMORY;
    ntobj_init(o, NT_DIRECTORY, NULL);
    ntstatus st = nt_return_handle(process_current(), o, a[0]);
    ntobj_unref(o);
    return st;
}

/* NtQueryDirectoryObject(handle, buffer, size, single, restart, *context, *ret_size)
 * Cada entrada es un DIRECTORY_BASIC_INFORMATION (dos UNICODE_STRING de 16
 * bytes), después una entrada vacía y al final los textos. */
ntstatus nt_NtQueryDirectoryObject(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    if (nt_handle_get(process_current(), a[0], NT_DIRECTORY) == NULL) return STATUS_INVALID_HANDLE;
    static const char *const names[] = { "C:" };
    static const char *const types[] = { "SymbolicLink" };
    const uint32_t count = 1;
    uint32_t size = (uint32_t)a[2];
    bool single = (a[3] & 0xff) != 0, restart = (a[4] & 0xff) != 0;
    uint32_t index = 0;
    if (!restart && a[5] != 0 && !copy_from_user(&index, a[5], 4)) return STATUS_ACCESS_VIOLATION;
    if (index >= count) return STATUS_NO_MORE_ENTRIES;
    uint32_t n = single ? 1 : count - index;
    uint8_t buf[256];
    memset(buf, 0, sizeof(buf));
    uint32_t pool = 32 * (n + 1);
    for (uint32_t i = 0; i < n; i++) {
        const char *strs[2] = { names[index + i], types[index + i] };
        for (int k = 0; k < 2; k++) {
            uint16_t len = 0;
            while (strs[k][len]) len++;
            uint8_t *e = buf + 32 * i + 16 * k;
            uint16_t bytes = (uint16_t)(len * 2);
            uint16_t max = (uint16_t)(bytes + 2);
            uint64_t ptr = a[1] + pool;
            memcpy(e, &bytes, 2);
            memcpy(e + 2, &max, 2);
            memcpy(e + 8, &ptr, 8);
            if (pool + max > sizeof(buf)) return STATUS_BUFFER_TOO_SMALL;
            for (uint16_t c = 0; c < len; c++) { buf[pool + 2 * c] = (uint8_t)strs[k][c]; buf[pool + 2 * c + 1] = 0; }
            pool += max;
        }
    }
    if (pool > size) {
        if (a[6] != 0) put_user32(a[6], pool);
        return STATUS_BUFFER_TOO_SMALL;
    }
    if (!copy_to_user(a[1], buf, pool)) return STATUS_ACCESS_VIOLATION;
    index += n;
    if (a[5] != 0) put_user32(a[5], index);
    if (a[6] != 0) put_user32(a[6], pool);
    return STATUS_SUCCESS;
}

ntstatus nt_NtOpenSymbolicLinkObject(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    (void)a;
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

/* --- Tokens (permisos del usuario) --- */

static ntstatus open_token(uint64_t out) {
    struct ntobj *o = kzalloc(sizeof(*o));
    if (o == NULL) return STATUS_NO_MEMORY;
    ntobj_init(o, NT_TOKEN, NULL);
    ntstatus st = nt_return_handle(process_current(), o, out);
    ntobj_unref(o);
    return st;
}

/* NtOpenProcessToken(process, access, *handle) */
ntstatus nt_NtOpenProcessToken(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    return open_token(a[2]);
}

/* NtOpenProcessTokenEx(process, access, attributes, *handle) */
ntstatus nt_NtOpenProcessTokenEx(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    return open_token(a[3]);
}

ntstatus nt_NtOpenThreadToken(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    (void)a;
    return STATUS_NO_TOKEN;
}

ntstatus nt_NtOpenThreadTokenEx(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    (void)a;
    return STATUS_NO_TOKEN;
}

/* NtAdjustPrivilegesToken(token, disable_all, new_state, length, prev_state, *ret_len):
 * MONE todavía no da privilegios especiales (crear enlaces, apagar, depurar...)
 * a ningún programa. Se responde como Windows a un usuario sin ellos: "no se
 * asignaron todos", sin cambiar nada. */
ntstatus nt_NtAdjustPrivilegesToken(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    uint32_t len = (uint32_t)a[3];
    if (a[4] != 0 && len >= 4 && !put_user32(a[4], 0)) return STATUS_ACCESS_VIOLATION;
    if (a[5] != 0 && !put_user32(a[5], 4)) return STATUS_ACCESS_VIOLATION;
    return STATUS_NOT_ALL_ASSIGNED;
}

/* SID del usuario: S-1-5-21-0-0-0-1000. */
static const uint8_t user_sid[] = {
    1, 5, 0, 0, 0, 0, 0, 5,       /* Revisión 1, 5 subautoridades, NT authority */
    21, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xe8, 3, 0, 0,
};

/* NtQueryInformationToken(token, class, buffer, length, *ret_len) */
ntstatus nt_NtQueryInformationToken(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    /* -4, -5 y -6: tokens "falsos" del proceso y del hilo actuales. */
    if (a[0] < (uint64_t)-6 && nt_handle_get(process_current(), a[0], NT_TOKEN) == NULL) {
        return STATUS_INVALID_HANDLE;
    }
    uint8_t b[64];
    memset(b, 0, sizeof(b));
    uint32_t cls = (uint32_t)a[1];
    switch (cls) {
    case 1: /* TokenUser: SID_AND_ATTRIBUTES + SID */
        put64(b, a[2] + 16);
        memcpy(b + 16, user_sid, sizeof(user_sid));
        if (a[3] >= 16 + sizeof(user_sid)) {
            if (!copy_to_user(a[2], b, 16 + sizeof(user_sid))) return STATUS_ACCESS_VIOLATION;
        }
        if (a[4] != 0) put_user32(a[4], 16 + sizeof(user_sid));
        return a[3] >= 16 + sizeof(user_sid) ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL;
    case 8:  /* TokenType: primario */
        put32(b, 1);
        return put_info(a[2], a[3], a[4], b, 4);
    case 18: /* TokenElevationType: por omisión */
        put32(b, 1);
        return put_info(a[2], a[3], a[4], b, 4);
    case 20: /* TokenElevation: no elevado */
        return put_info(a[2], a[3], a[4], b, 4);
    case 12: /* TokenSessionId */
        put32(b, 1);
        return put_info(a[2], a[3], a[4], b, 4);
    default:
        kprintf("MONE: NtQueryInformationToken clase %u no soportada\n", cls);
        return STATUS_INVALID_INFO_CLASS;
    }
}
