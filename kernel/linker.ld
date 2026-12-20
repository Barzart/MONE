/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Script de enlace del kernel de MONE (x86-64, protocolo Limine). */
OUTPUT_FORMAT(elf64-x86-64)
ENTRY(kmain)

PHDRS
{
    limine_requests PT_LOAD FLAGS(0x06);
    text            PT_LOAD FLAGS(0x05);
    rodata          PT_LOAD FLAGS(0x04);
    data            PT_LOAD FLAGS(0x06);
    dynamic         PT_DYNAMIC FLAGS(0x06);
}

SECTIONS
{
    /* El protocolo Limine carga el kernel en los 2 GiB superiores. Es un
     * ejecutable PIE: Limine lo corre a una dirección al azar (KASLR) y
     * aplica las reubicaciones de .rela.dyn. */
    . = 0xffffffff80000000;
    __kernel_start = .;

    .limine_requests : {
        KEEP(*(.limine_requests_start))
        KEEP(*(.limine_requests))
        KEEP(*(.limine_requests_end))
    } :limine_requests
    __requests_end = .;

    . = ALIGN(CONSTANT(MAXPAGESIZE));
    __text_start = .;
    .text : { *(.text .text.*) } :text
    __text_end = .;

    . = ALIGN(CONSTANT(MAXPAGESIZE));
    __rodata_start = .;
    .rodata : { *(.rodata .rodata.*) } :rodata
    __rodata_end = .;

    . = ALIGN(CONSTANT(MAXPAGESIZE));
    __data_start = .;
    .data : { *(.data .data.*) } :data
    .dynamic : { *(.dynamic) } :data :dynamic
    .rela.dyn : { *(.rela.dyn .rela.*) } :data
    .bss  : { *(.bss .bss.*) *(COMMON) } :data
    __data_end = .;

    __kernel_end = .;

    /DISCARD/ : { *(.eh_frame*) *(.note .note.*) }
}
