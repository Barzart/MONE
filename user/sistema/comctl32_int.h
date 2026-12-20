/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Lo que comparten los archivos de la comctl32.dll de MONE. */
#ifndef MONE_COMCTL32_INT_H
#define MONE_COMCTL32_INT_H

#define _COMCTL32_
#include <windows.h>
#include <commctrl.h>
#include "gdi_mone.h"

extern HINSTANCE comctl_self;

void *cc_alloc(size_t n);
void *cc_realloc(void *p, size_t n);
void cc_free(void *p);
/* Copia de una cadena (NULL si s es NULL o LPSTR_TEXTCALLBACKW). */
WCHAR *cc_dup(LPCWSTR s);
WCHAR *cc_dup_a(LPCSTR s);
/* Manda WM_NOTIFY a la madre de h con el código dado (llena nm->hwndFrom,
 * idFrom y code). */
LRESULT cc_notify(HWND h, UINT code, NMHDR *nm);
/* Pincel de un color (se guarda: no hace falta borrarlo). */
HBRUSH cc_brush(COLORREF c);
void cc_fill(HDC dc, int l, int t, int r, int b, COLORREF c);

/* imagenes.c: listas de imágenes. */
BOOL imagelist_valid(HIMAGELIST il);
/* Imágenes propias de comctl32 (TB_LOADIMAGES, HINST_COMMCTRL): las de la
 * barra de herramientas estándar y de las vistas. */
int imagelist_add_builtin(HIMAGELIST il, UINT_PTR which);

/* lista.c, barras.c */
void listview_register(void);
void bars_register(void);

#endif
