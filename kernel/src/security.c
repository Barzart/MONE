/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Protecciones del procesador y del kernel.
 *
 *  - SMEP: el kernel no puede ejecutar código de la mitad de los programas.
 *    Un fallo del kernel que salte a una dirección elegida por un programa
 *    se detiene en lugar de ejecutar el código del atacante.
 *  - SMAP: el kernel no puede leer ni escribir la memoria de los programas
 *    salvo dentro de user_copy (usercopy.S), que la abre un instante. Así un
 *    puntero del programa usado por error en el kernel se detecta enseguida.
 *  - UMIP: los programas no pueden leer con sgdt/sidt dónde están las tablas
 *    del kernel (eso ayudaría a saltarse las direcciones al azar).
 *  - Pila protegida: el compilador pone un valor secreto en la pila de cada
 *    función con arreglos; si un desbordamiento lo pisa, el sistema se
 *    detiene antes de usar la dirección de retorno pisada. */
#include "security.h"
#include "console.h"
#include "cpu.h"

#define CR4_UMIP (1ULL << 11)
#define CR4_SMEP (1ULL << 20)
#define CR4_SMAP (1ULL << 21)

uint8_t smap_active;
uint64_t __stack_chk_guard = 0x4d4f4e4553454755ULL;

/* RDRAND si existe; si no, el contador de ciclos (al arrancar cambia mucho
 * de una vez a otra, aunque es más débil). El generador del kernel todavía
 * no está listo a esta altura. */
__attribute__((no_stack_protector)) void security_early_init(void) {
    uint32_t a, b, c, d;
    uint64_t v = cpu_rdtsc() * 0x9e3779b97f4a7c15ULL;
    cpu_cpuid(1, 0, &a, &b, &c, &d);
    if (c & (1u << 30)) {
        for (int i = 0; i < 10; i++) {
            uint64_t r;
            uint8_t ok;
            __asm__ volatile ("rdrand %0; setc %1" : "=r"(r), "=qm"(ok));
            if (ok) { v ^= r; break; }
        }
    }
    v ^= cpu_rdtsc() << 17;
    /* El primer byte en 0 corta las copias de cadenas que intenten pisarlo. */
    __stack_chk_guard = v & ~0xffULL;
}

__attribute__((noreturn)) void __stack_chk_fail(void) {
    kpanic("se detecto un desbordamiento de pila en el kernel");
}

static bool has_smep, has_smap, has_umip;

void security_init(void) {
    uint32_t a, b, c, d;
    cpu_cpuid(0, 0, &a, &b, &c, &d);
    if (a >= 7) {
        cpu_cpuid(7, 0, &a, &b, &c, &d);
        has_smep = (b & (1u << 7)) != 0;
        has_smap = (b & (1u << 20)) != 0;
        has_umip = (c & (1u << 2)) != 0;
    }
    uint64_t cr4 = read_cr4();
    if (has_smep) cr4 |= CR4_SMEP;
    if (has_umip) cr4 |= CR4_UMIP;
    if (has_smap) {
        /* Primero la marca: desde aquí user_copy usa stac/clac. */
        smap_active = 1;
        __asm__ volatile ("clac" ::: "memory");
        cr4 |= CR4_SMAP;
    }
    write_cr4(cr4);
    kprintf("Seguridad: SMEP %s, SMAP %s, UMIP %s, memoria no ejecutable, pila del kernel protegida\n",
            has_smep ? "activo" : "no disponible", has_smap ? "activo" : "no disponible",
            has_umip ? "activo" : "no disponible");
}

bool security_smep(void) { return has_smep; }
bool security_smap(void) { return has_smap; }
bool security_umip(void) { return has_umip; }
