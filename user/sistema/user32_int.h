/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* Lo que comparten los archivos de la user32.dll de MONE. */
#ifndef MONE_USER32_INT_H
#define MONE_USER32_INT_H

#include <windows.h>
#include "moneui.h"

/* Marco de una ventana de Windows 10 (lo que suman AdjustWindowRect y
 * CreateWindow alrededor del área de adentro). */
#define FRAME_X      8
#define FRAME_TOP    31
#define FRAME_BOTTOM 8
#define MENU_BAR_H   20
#define WND_MAGIC    0x574e444du

enum control { CTRL_NONE, CTRL_BUTTON, CTRL_STATIC, CTRL_EDIT, CTRL_LISTBOX, CTRL_COMBOBOX, CTRL_MENU, CTRL_DIALOG };

struct wclass {
    BOOL used;
    ATOM atom;
    WCHAR name[64];
    WNDPROC proc;
    BOOL ansi;
    UINT style;
    int extra;
    HINSTANCE inst;
    HBRUSH background;
    HCURSOR cursor;
    HICON icon;
    enum control control;
    LPWSTR menu_name;           /* lpszMenuName (copia, o número de recurso). */
};

struct wnd {
    DWORD magic;
    HWND handle;
    struct wclass *cls;
    WNDPROC proc;
    BOOL ansi;
    WCHAR *text;
    DWORD style, exstyle;
    struct wnd *parent, *child, *next; /* Hijas en orden de creación. */
    struct wnd *owner;
    RECT rect;                  /* Área de adentro: en la pantalla (principal) o en la madre. */
    LONG_PTR id, userdata;
    HINSTANCE inst;
    HFONT font;
    BYTE *extra;
    /* Solo las principales: */
    ULONG kid;
    DWORD *bits;
    int bw, bh;
    BOOL invalid, erase;
    RECT dirty;
    /* Controles: */
    BOOL pressed, checked;
    BOOL destroying;
    /* Menú de la ventana principal (barra de arriba, menu_h puntos). */
    HMENU menu;
    int menu_h;
    int menu_open;              /* Opción de la barra abierta, o -1. */
    BOOL popup;                 /* Sin marco (menús, listas). */
    void *data;                 /* Datos propios de los controles y diálogos. */
};


LONG mone_ui(ULONG code, ULONG_PTR arg);
void *alloc(size_t n);
void release(void *p);
int wlen(LPCWSTR s);
WCHAR *dup_w(LPCWSTR s);
WCHAR *a_to_w(LPCSTR s);
struct wnd *W(HWND h);
struct wnd *top_of(struct wnd *w);
RECT in_top(struct wnd *w);
LRESULT wsend(struct wnd *w, BOOL ansi, UINT msg, WPARAM wp, LPARAM lp);
BOOL post(HWND h, UINT msg, WPARAM wp, LPARAM lp);
void present(struct wnd *top, const RECT *r);
void register_builtin(LPCWSTR name, WNDPROC proc, enum control c);
HBRUSH real_brush(HBRUSH b);
HBRUSH class_brush(struct wnd *w);
void refresh_position(struct wnd *top);
HBRUSH control_brush(struct wnd *w, HDC dc, UINT ctl);
LRESULT def_text(struct wnd *w, UINT msg, WPARAM wp, LPARAM lp, BOOL ansi);

/* menus.c */
void menus_init(void);
void draw_menubar(struct wnd *top);
void menubar_click(struct wnd *top, int x);
void menus_check_focus(void);
BOOL menus_open(void);
HMENU load_menu_name(HINSTANCE inst, LPCWSTR name);
int menu_count(HMENU m);

/* dialogos.c */
void dialogs_init(void);

/* edicion.c */
void edit_init(void);

/* portapapeles.c */
BOOL clipboard_set_text(HWND owner, LPCWSTR s, int n);
WCHAR *clipboard_get_text(HWND owner);

#endif
