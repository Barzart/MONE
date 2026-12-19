#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Genera kernel/src/nt_syscalls.def a partir de dlls/ntdll/ntsyscalls.h de
# Wine. La ntdll.dll de Wine llama al kernel con estos números; MONE debe usar
# los mismos que la versión de Wine que se pone en el disco.
#   scripts/wine-syscalls.sh <carpeta de las fuentes de Wine> [versión]
set -eu
src="$1/dlls/ntdll/ntsyscalls.h"
out="$(dirname "$0")/../kernel/src/nt_syscalls.def"
{
    echo "/* Generado por scripts/wine-syscalls.sh desde Wine ${2:-}. No editar. */"
    echo "/* NT_SYSCALL(número, nombre, bytes de argumentos) */"
    sed -n '/^#ifdef _WIN64/,/^#else/p' "$src" \
        | sed -n 's/.*SYSCALL_ENTRY[A-Za-z_]*( *\(0x[0-9a-f]*\), *\([A-Za-z0-9_]*\), *\([0-9]*\) ).*/NT_SYSCALL(\1, \2, \3)/p'
} > "$out"
echo "$(grep -c NT_SYSCALL "$out") llamadas escritas en $out"
