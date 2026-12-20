/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Funciones propias de la gdi32.dll de MONE que usa su user32.dll. */
#ifndef MONE_GDI_MONE_H
#define MONE_GDI_MONE_H

#include <windows.h>

/* Un DC que dibuja en bits (w x h puntos, pitch puntos por fila). El (0, 0)
 * del DC cae en (ox, oy) de la imagen y nada se dibuja fuera de clip. */
HDC WINAPI MoneCreateDC(DWORD *bits, int w, int h, int pitch, int ox, int oy, const RECT *clip);
BOOL WINAPI MoneDeleteDC(HDC dc);
int WINAPI MoneFillRect(HDC dc, const RECT *r, HBRUSH brush);
/* Una imagen desde una DIB en memoria (encabezado, colores y puntos), como
 * las de los recursos RT_BITMAP. size: bytes que se pueden leer. */
HBITMAP WINAPI MoneBitmapFromDIB(const BITMAPINFO *info, SIZE_T size);
/* Ancho en puntos de n letras (n < 0: hasta el 0) con la letra f (NULL:
 * la del sistema, MONE Letra de 14). */
int WINAPI MoneTextWidth(HFONT f, LPCWSTR s, int n);
/* Alto de una línea de texto con la letra f (NULL: la del sistema). */
int WINAPI MoneFontHeight(HFONT f);

/* Puntos ARGB (alfa arriba, sin premultiplicar), pitch puntos por fila,
 * mezclados sobre el DC en (x, y). flags & 1: en gris (desactivado). */
BOOL WINAPI MoneDrawPixels(HDC dc, int x, int y, int w, int h, const DWORD *argb, int pitch, DWORD flags);

#endif
