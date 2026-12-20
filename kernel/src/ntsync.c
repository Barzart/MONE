/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Sincronización para los programas de Windows: eventos, mutex, semáforos,
 * esperas y pausas.
 *
 * Esperas: se mira el estado y, si hay que esperar, el hilo duerme hasta
 * que algo cambia (nt_wake_waiters lo despierta) o se cumple el plazo. Por
 * seguridad vuelve a mirar al menos cada WAIT_SLICE_MS, y así también
 * atiende enseguida un pedido de terminar. Antes se miraba cada 10 ms. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "console.h"
#include "heap.h"
#include "nt.h"
#include "ntsection.h"
#include "process.h"
#include "sched.h"
#include "timer.h"
#include "usercopy.h"

#define STATUS_ALERTED          0x00000101u
#define WAIT_SLICE_MS           100

/* Duerme hasta el plazo (como mucho WAIT_SLICE_MS) o hasta un aviso
 * (alertable: también NtAlertThreadByThreadId). */
static void wait_sleep(uint64_t deadline, bool alertable) {
    struct thread *t = thread_current();
    uint64_t now = timer_ticks();
    uint64_t ticks = deadline > now ? deadline - now : 1;
    uint64_t max_ticks = WAIT_SLICE_MS * TIMER_HZ / 1000;
    if (ticks > max_ticks) ticks = max_ticks;
    uint64_t ms = ticks * 1000 / TIMER_HZ;
    if (ms == 0) ms = 1;
    static volatile bool never;
    struct process *p = process_current();
    bool held = p->nt_owner == t;
    if (held) nt_unlock(p);
    thread_sleep_unless(ms, &t->nt_wake_pending, alertable ? &t->nt_alerted : &never);
    if (held) nt_lock(p);
}
#define STATUS_NO_YIELD         0x40000024u
#define MAX_WAIT_OBJECTS        64

struct nt_event {
    struct ntobj obj;
    bool manual;
    bool signaled;
};

struct nt_mutant {
    struct ntobj obj;
    struct thread *owner;
    uint32_t count;
    bool abandoned;            /* Su dueño terminó sin soltarlo. */
    struct nt_mutant *next;    /* Lista de todos los mutex (ver nt_mutants_abandon). */
};

static struct nt_mutant *mutants;

struct nt_semaphore {
    struct ntobj obj;
    int32_t count;
    int32_t max;
};

static bool event_signaled(struct ntobj *o, struct thread *t) {
    (void)t;
    return ((struct nt_event *)o)->signaled;
}

static void event_consume(struct ntobj *o, struct thread *t) {
    (void)t;
    struct nt_event *e = (struct nt_event *)o;
    if (!e->manual) e->signaled = false;
}

static bool mutant_signaled(struct ntobj *o, struct thread *t) {
    struct nt_mutant *m = (struct nt_mutant *)o;
    return m->owner == NULL || m->owner == t;
}

static void mutant_consume(struct ntobj *o, struct thread *t) {
    struct nt_mutant *m = (struct nt_mutant *)o;
    m->owner = t;
    m->count++;
}

/* Lo que devuelve una espera que tomó objs[i]: si era un mutex abandonado,
 * avisa con STATUS_ABANDONED_WAIT_0 (como Windows) y deja de estarlo. */
static ntstatus took(struct ntobj *o, uint32_t i) {
    if (o->type == NT_MUTANT && ((struct nt_mutant *)o)->abandoned) {
        ((struct nt_mutant *)o)->abandoned = false;
        return STATUS_ABANDONED_WAIT_0 + i;
    }
    return STATUS_WAIT_0 + i;
}

static void mutant_destroy(struct ntobj *o) {
    struct nt_mutant *m = (struct nt_mutant *)o;
    uint64_t flags;
    __asm__ volatile ("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    for (struct nt_mutant **link = &mutants; *link != NULL; link = &(*link)->next) {
        if (*link == m) { *link = m->next; break; }
    }
    if (flags & 0x200) __asm__ volatile ("sti");
    kfree(m);
}

/* Un hilo termina: los mutex que tenía quedan libres y "abandonados". Antes
 * quedaban con un puntero al hilo ya liberado. */
void nt_mutants_abandon(struct thread *t) {
    bool any = false;
    uint64_t flags;
    __asm__ volatile ("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    for (struct nt_mutant *m = mutants; m != NULL; m = m->next) {
        if (m->owner == t) {
            m->owner = NULL;
            m->count = 0;
            m->abandoned = true;
            any = true;
        }
    }
    if (flags & 0x200) __asm__ volatile ("sti");
    if (any) nt_wake_waiters(NULL);
}

static bool semaphore_signaled(struct ntobj *o, struct thread *t) {
    (void)t;
    return ((struct nt_semaphore *)o)->count > 0;
}

static void semaphore_consume(struct ntobj *o, struct thread *t) {
    (void)t;
    ((struct nt_semaphore *)o)->count--;
}

/* Un objeto sin función "signaled" (archivos, etc.) se considera siempre listo. */
static bool is_signaled(struct ntobj *o, struct thread *t) {
    return o->signaled == NULL || o->signaled(o, t);
}

static void consume(struct ntobj *o, struct thread *t) {
    if (o->consume != NULL) o->consume(o, t);
}

/* Lee un plazo (LARGE_INTEGER de 100 ns; negativo = relativo) y devuelve el
 * pulso del reloj en que vence. UINT64_MAX = sin plazo. */
static bool read_deadline(uint64_t ptr, uint64_t *deadline) {
    if (ptr == 0) {
        *deadline = UINT64_MAX;
        return true;
    }
    int64_t v;
    if (!copy_from_user(&v, ptr, 8)) return false;
    uint64_t now = timer_ticks();
    uint64_t rel100ns;
    if (v < 0) {
        rel100ns = (uint64_t)(-(v + 1)) + 1;
    } else {
        uint64_t t = nt_system_time();
        rel100ns = (uint64_t)v > t ? (uint64_t)v - t : 0;
    }
    uint64_t ticks = (rel100ns + (10000000 / TIMER_HZ) - 1) / (10000000 / TIMER_HZ);
    *deadline = now + ticks;
    return true;
}

static ntstatus wait_objects(struct ntobj **objs, uint32_t count, bool all, uint64_t deadline, bool alertable) {
    struct thread *t = thread_current();
    for (;;) {
        t->nt_wake_pending = false;
        if (all) {
            bool ok = true;
            for (uint32_t i = 0; i < count && ok; i++) ok = is_signaled(objs[i], t);
            if (ok) {
                ntstatus st = STATUS_WAIT_0;
                for (uint32_t i = 0; i < count; i++) {
                    consume(objs[i], t);
                    if (took(objs[i], 0) != STATUS_WAIT_0) st = STATUS_ABANDONED_WAIT_0;
                }
                return st;
            }
        } else {
            for (uint32_t i = 0; i < count; i++) {
                if (is_signaled(objs[i], t)) {
                    consume(objs[i], t);
                    return took(objs[i], i);
                }
            }
        }
        if (alertable && t->nt_alerted) {
            t->nt_alerted = false;
            return STATUS_USER_APC;
        }
        if (timer_ticks() >= deadline) return STATUS_TIMEOUT;
        if (t->kill_pending) return STATUS_THREAD_IS_TERMINATING;
        wait_sleep(deadline, alertable);
    }
}

/* NtWaitForSingleObject(handle, alertable, *timeout) */
ntstatus nt_NtWaitForSingleObject(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct ntobj *o = nt_handle_get(process_current(), a[0], 0);
    if (o == NULL) return STATUS_INVALID_HANDLE;
    uint64_t deadline;
    if (!read_deadline(a[2], &deadline)) return STATUS_ACCESS_VIOLATION;
    ntobj_ref(o);
    ntstatus st = wait_objects(&o, 1, false, deadline, (uint8_t)a[1] != 0);
    ntobj_unref(o);
    return st;
}

/* NtWaitForMultipleObjects(count, *handles, type, alertable, *timeout) */
ntstatus nt_NtWaitForMultipleObjects(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    uint32_t count = (uint32_t)a[0];
    if (count == 0 || count > MAX_WAIT_OBJECTS) return STATUS_INVALID_PARAMETER;
    uint64_t handles[MAX_WAIT_OBJECTS];
    struct ntobj *objs[MAX_WAIT_OBJECTS];
    if (!copy_from_user(handles, a[1], count * 8)) return STATUS_ACCESS_VIOLATION;
    uint64_t deadline;
    if (!read_deadline(a[4], &deadline)) return STATUS_ACCESS_VIOLATION;
    struct process *p = process_current();
    for (uint32_t i = 0; i < count; i++) {
        objs[i] = nt_handle_get(p, handles[i], 0);
        if (objs[i] == NULL) return STATUS_INVALID_HANDLE;
    }
    for (uint32_t i = 0; i < count; i++) ntobj_ref(objs[i]);
    ntstatus st = wait_objects(objs, count, (uint32_t)a[2] == 0 /* WaitAll */, deadline, (uint8_t)a[3] != 0);
    for (uint32_t i = 0; i < count; i++) ntobj_unref(objs[i]);
    return st;
}

/* NtSignalAndWaitForSingleObject(signal, wait, alertable, *timeout) */
ntstatus nt_NtSignalAndWaitForSingleObject(struct interrupt_frame *f, const uint64_t *a) {
    struct process *p = process_current();
    struct ntobj *s = nt_handle_get(p, a[0], 0);
    if (s == NULL) return STATUS_INVALID_HANDLE;
    if (s->type == NT_EVENT) ((struct nt_event *)s)->signaled = true;
    else if (s->type == NT_SEMAPHORE) {
        struct nt_semaphore *sem = (struct nt_semaphore *)s;
        if (sem->count >= sem->max) return STATUS_SEMAPHORE_LIMIT_EXCEEDED;
        sem->count++;
    } else if (s->type == NT_MUTANT) {
        struct nt_mutant *m = (struct nt_mutant *)s;
        if (m->owner != thread_current()) return STATUS_MUTANT_NOT_OWNED;
        if (--m->count == 0) m->owner = NULL;
    } else return STATUS_OBJECT_TYPE_MISMATCH;
    nt_wake_waiters(p);
    uint64_t b[3] = { a[1], a[2], a[3] };
    return nt_NtWaitForSingleObject(f, b);
}

/* NtDelayExecution(alertable, *interval) */
ntstatus nt_NtDelayExecution(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    uint64_t deadline;
    if (!read_deadline(a[1], &deadline)) return STATUS_ACCESS_VIOLATION;
    if (deadline == timer_ticks()) {
        nt_yield();
        return STATUS_SUCCESS;
    }
    struct thread *t = thread_current();
    while (timer_ticks() < deadline) {
        if ((uint8_t)a[0] && t->nt_alerted) {
            t->nt_alerted = false;
            return STATUS_USER_APC;
        }
        if (t->kill_pending) return STATUS_THREAD_IS_TERMINATING;
        t->nt_wake_pending = false; /* Una pausa no espera objetos: solo el plazo o un aviso. */
        wait_sleep(deadline, (uint8_t)a[0] != 0);
    }
    return STATUS_SUCCESS;
}

ntstatus nt_NtYieldExecution(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    (void)a;
    nt_yield();
    return STATUS_SUCCESS;
}

/* --- Eventos --- */

static ntstatus create_object(struct ntobj *o, uint64_t out) {
    ntstatus st = nt_return_handle(process_current(), o, out);
    ntobj_unref(o);
    return st;
}

/* NtCreateEvent(*handle, access, attr, type, initial) */
ntstatus nt_NtCreateEvent(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct nt_event *e = kzalloc(sizeof(*e));
    if (e == NULL) return STATUS_NO_MEMORY;
    ntobj_init(&e->obj, NT_EVENT, NULL);
    e->obj.signaled = event_signaled;
    e->obj.consume = event_consume;
    e->manual = (uint32_t)a[3] == 0; /* NotificationEvent */
    e->signaled = (uint8_t)a[4] != 0;
    return create_object(&e->obj, a[0]);
}

ntstatus nt_NtOpenEvent(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    (void)a;
    return STATUS_OBJECT_NAME_NOT_FOUND; /* Todavía no hay objetos con nombre. */
}

/* Algo pasó a tener señal: los hilos del proceso que duermen esperando lo
 * comprueban ya, en vez de en su siguiente vuelta. */
void nt_wake_waiters(struct process *p) {
    /* Todos los programas: un hijo que termina o un objeto con nombre
     * despierta también a hilos de otro proceso. */
    (void)p;
    uint64_t flags = sched_lock();
    for (struct thread *t = sched_threads(); t != NULL; t = t->next) {
        if (t->process == NULL || !t->process->windows) continue;
        t->nt_wake_pending = true;
        if (t->state == THREAD_SLEEPING) thread_wake(t);
    }
    sched_unlock(flags);
}

void nt_event_set(struct process *p, uint64_t handle) {
    struct nt_event *e = (struct nt_event *)nt_handle_get(p, handle, NT_EVENT);
    if (e != NULL) {
        e->signaled = true;
        nt_wake_waiters(p);
    }
}

static ntstatus event_change(const uint64_t *a, int op) {
    struct nt_event *e = (struct nt_event *)nt_handle_get(process_current(), a[0], NT_EVENT);
    if (e == NULL) return STATUS_INVALID_HANDLE;
    uint32_t prev = e->signaled;
    e->signaled = op == 1;
    if (op == 2) {
        /* Pulso: despierta a quien ya espera; aquí basta con dejarlo sin señal. */
        e->signaled = false;
    }
    if (op == 1) nt_wake_waiters(process_current());
    if (op != 3 && a[1] != 0) put_user32(a[1], prev);
    return STATUS_SUCCESS;
}

ntstatus nt_NtSetEvent(struct interrupt_frame *f, const uint64_t *a) { (void)f; return event_change(a, 1); }
ntstatus nt_NtResetEvent(struct interrupt_frame *f, const uint64_t *a) { (void)f; return event_change(a, 0); }
ntstatus nt_NtPulseEvent(struct interrupt_frame *f, const uint64_t *a) { (void)f; return event_change(a, 2); }
ntstatus nt_NtClearEvent(struct interrupt_frame *f, const uint64_t *a) { (void)f; return event_change(a, 3); }
ntstatus nt_NtSetEventBoostPriority(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    uint64_t b[2] = { a[0], 0 };
    return event_change(b, 1);
}

/* NtQueryEvent(handle, class, buffer, length, *ret_len) */
ntstatus nt_NtQueryEvent(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct nt_event *e = (struct nt_event *)nt_handle_get(process_current(), a[0], NT_EVENT);
    if (e == NULL) return STATUS_INVALID_HANDLE;
    if (a[1] != 0) return STATUS_INVALID_INFO_CLASS;
    if (a[3] < 8) return STATUS_INFO_LENGTH_MISMATCH;
    uint32_t info[2] = { e->manual ? 0u : 1u, e->signaled };
    if (!copy_to_user(a[2], info, 8)) return STATUS_ACCESS_VIOLATION;
    if (a[4] != 0) put_user32(a[4], 8);
    return STATUS_SUCCESS;
}

/* --- Mutex (mutant) --- */

/* NtCreateMutant(*handle, access, attr, initial_owner) */
ntstatus nt_NtCreateMutant(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct nt_mutant *m = kzalloc(sizeof(*m));
    if (m == NULL) return STATUS_NO_MEMORY;
    ntobj_init(&m->obj, NT_MUTANT, mutant_destroy);
    m->obj.signaled = mutant_signaled;
    m->obj.consume = mutant_consume;
    if ((uint8_t)a[3]) {
        m->owner = thread_current();
        m->count = 1;
    }
    uint64_t flags;
    __asm__ volatile ("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    m->next = mutants;
    mutants = m;
    if (flags & 0x200) __asm__ volatile ("sti");
    return create_object(&m->obj, a[0]);
}

ntstatus nt_NtOpenMutant(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    (void)a;
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

/* NtReleaseMutant(handle, *prev_count) */
ntstatus nt_NtReleaseMutant(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct nt_mutant *m = (struct nt_mutant *)nt_handle_get(process_current(), a[0], NT_MUTANT);
    if (m == NULL) return STATUS_INVALID_HANDLE;
    if (m->owner != thread_current()) return STATUS_MUTANT_NOT_OWNED;
    uint32_t prev = m->count;
    if (--m->count == 0) {
        m->owner = NULL;
        nt_wake_waiters(process_current());
    }
    if (a[1] != 0) put_user32(a[1], prev);
    return STATUS_SUCCESS;
}

/* --- Semáforos --- */

/* NtCreateSemaphore(*handle, access, attr, initial, max) */
ntstatus nt_NtCreateSemaphore(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    int32_t initial = (int32_t)a[3], max = (int32_t)a[4];
    if (max <= 0 || initial < 0 || initial > max) return STATUS_INVALID_PARAMETER;
    struct nt_semaphore *s = kzalloc(sizeof(*s));
    if (s == NULL) return STATUS_NO_MEMORY;
    ntobj_init(&s->obj, NT_SEMAPHORE, NULL);
    s->obj.signaled = semaphore_signaled;
    s->obj.consume = semaphore_consume;
    s->count = initial;
    s->max = max;
    return create_object(&s->obj, a[0]);
}

ntstatus nt_NtOpenSemaphore(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    (void)a;
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

/* NtReleaseSemaphore(handle, count, *prev) */
ntstatus nt_NtReleaseSemaphore(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct nt_semaphore *s = (struct nt_semaphore *)nt_handle_get(process_current(), a[0], NT_SEMAPHORE);
    if (s == NULL) return STATUS_INVALID_HANDLE;
    int32_t n = (int32_t)a[1];
    if (n <= 0 || n > s->max - s->count) return STATUS_SEMAPHORE_LIMIT_EXCEEDED;
    int32_t prev = s->count;
    s->count += n;
    nt_wake_waiters(process_current());
    if (a[2] != 0) put_user32(a[2], (uint32_t)prev);
    return STATUS_SUCCESS;
}

/* --- Esperas por dirección (las usa ntdll para candados ligeros) --- */

/* NtWaitForAlertByThreadId(address, *timeout) */
ntstatus nt_NtWaitForAlertByThreadId(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct thread *t = thread_current();
    uint64_t deadline;
    if (!read_deadline(a[1], &deadline)) return STATUS_ACCESS_VIOLATION;
    for (;;) {
        if (t->nt_alerted) {
            t->nt_alerted = false;
            return STATUS_ALERTED;
        }
        if (timer_ticks() >= deadline) return STATUS_TIMEOUT;
        if (t->kill_pending) return STATUS_THREAD_IS_TERMINATING;
        t->nt_wake_pending = false;
        wait_sleep(deadline, true);
    }
}

/* NtAlertThreadByThreadId(tid) */
ntstatus nt_NtAlertThreadByThreadId(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    ntstatus st = STATUS_INVALID_CID;
    uint64_t flags = sched_lock();
    for (struct thread *t = sched_threads(); t != NULL; t = t->next) {
        if ((uint64_t)t->id == a[0] && t->process == process_current() && t->state != THREAD_DEAD) {
            t->nt_alerted = true;
            thread_wake(t); /* Si dormía esperando el aviso, sigue ya. */
            st = STATUS_SUCCESS;
            break;
        }
    }
    sched_unlock(flags);
    return st;
}

/* NtCreateKeyedEvent: los candados de ntdll de Wine ya no los usan; se da un
 * objeto para que quien lo pida pueda seguir. */
ntstatus nt_NtCreateKeyedEvent(struct interrupt_frame *f, const uint64_t *a) {
    (void)f;
    struct ntobj *o = kzalloc(sizeof(*o));
    if (o == NULL) return STATUS_NO_MEMORY;
    ntobj_init(o, NT_KEYED_EVENT, NULL);
    return create_object(o, a[0]);
}
