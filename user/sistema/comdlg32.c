/* comdlg32 de MONE: los cuadros comunes (abrir, guardar, buscar, reemplazar,
 * letra e imprimir) hechos con los diálogos de user32 de MONE.
 *
 * Copyright (C) 2026 el proyecto MONE
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * Los cuadros se arman como plantillas de diálogo en memoria y se muestran con
 * DialogBoxIndirectParamW o CreateDialogIndirectParamW. Todos los textos que
 * se copian a memoria del programa respetan el tamaño que el programa dio.
 */
#define _COMDLG32_
#include <windows.h>
#include <commdlg.h>
#include <cderr.h>
#include <dlgs.h>
#include <shlwapi.h>
#include "minic.h"

static DWORD last_error;

DWORD WINAPI CommDlgExtendedError(void) { return last_error; }

static void *alloc(size_t n) { return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n); }
static void release(void *p) { if (p != NULL) HeapFree(GetProcessHeap(), 0, p); }

/* Copia como lstrcpynW: siempre termina en cero si size > 0. */
static void copy_w(WCHAR *dst, size_t size, const WCHAR *src) {
    if (dst == NULL || size == 0) return;
    size_t i = 0;
    for (; src != NULL && src[i] != 0 && i + 1 < size; i++) dst[i] = src[i];
    dst[i] = 0;
}

/* ---- Plantillas de diálogo en memoria ---- */

#define TPL_WORDS 2048

struct tpl {
    WORD *buf;
    size_t n;
    WORD *count;
    BOOL bad;
};

static void tw(struct tpl *t, WORD v) {
    if (t->n >= TPL_WORDS) { t->bad = TRUE; return; }
    t->buf[t->n++] = v;
}

static void tdw(struct tpl *t, DWORD v) { tw(t, LOWORD(v)); tw(t, HIWORD(v)); }

static void tstr(struct tpl *t, const WCHAR *s) {
    while (s != NULL && *s) tw(t, *s++);
    tw(t, 0);
}

static BOOL tpl_begin(struct tpl *t, DWORD style, short cx, short cy, const WCHAR *title) {
    t->buf = alloc(TPL_WORDS * sizeof(WORD));
    t->n = 0;
    t->bad = t->buf == NULL;
    if (t->bad) return FALSE;
    tdw(t, style);
    tdw(t, 0);
    t->count = &t->buf[t->n];
    tw(t, 0);
    tw(t, 0); tw(t, 0); tw(t, (WORD)cx); tw(t, (WORD)cy);
    tw(t, 0); /* Sin menú. */
    tw(t, 0); /* Clase de diálogo. */
    tstr(t, title);
    return TRUE;
}

enum { C_BUTTON = 0x80, C_EDIT = 0x81, C_STATIC = 0x82, C_LISTBOX = 0x83, C_COMBO = 0x85 };

static void tpl_item(struct tpl *t, WORD cls, DWORD style, short x, short y, short cx, short cy, WORD id,
                     const WCHAR *text) {
    if (t->n & 1) tw(t, 0); /* Alinear a 4 bytes. */
    tdw(t, style | WS_CHILD | WS_VISIBLE);
    tdw(t, 0);
    tw(t, (WORD)x); tw(t, (WORD)y); tw(t, (WORD)cx); tw(t, (WORD)cy);
    tw(t, id);
    tw(t, 0xffff); tw(t, cls);
    tstr(t, text);
    tw(t, 0);
    if (!t->bad) (*t->count)++;
}

/* ---- Abrir y guardar ---- */

#define IDC_FOLDER 1300 /* Fuera de los números de dlgs.h (lst1 es 1120). */
#define IDC_UP     1301

struct ofs {
    OPENFILENAMEW *ofn;
    BOOL save;
    HWND dlg, child;
    WCHAR dir[MAX_PATH];
    WCHAR spec[MAX_PATH];  /* Filtro actual, como "*.txt;*.log". */
    WCHAR result[MAX_PATH];
};

static BOOL is_dir(const WCHAR *path) {
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static BOOL exists(const WCHAR *path) { return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }

static BOOL has_wildcard(const WCHAR *s) {
    for (; s != NULL && *s; s++) if (*s == '*' || *s == '?') return TRUE;
    return FALSE;
}

/* El filtro número index (desde 1): "Texto\0*.txt\0Todos\0*.*\0\0". */
static const WCHAR *filter_spec(const WCHAR *filter, DWORD index) {
    if (filter == NULL) return NULL;
    for (DWORD i = 1; *filter; i++) {
        filter += lstrlenW(filter) + 1; /* Nombre. */
        if (*filter == 0) return NULL;
        if (i == index) return filter;
        filter += lstrlenW(filter) + 1; /* Patrón. */
    }
    return NULL;
}

/* Une la carpeta y un nombre; un nombre con unidad o \ al inicio queda igual. */
static BOOL join_path(WCHAR *out, size_t size, const WCHAR *dir, const WCHAR *name) {
    if ((name[0] && name[1] == ':') || name[0] == '\\' || name[0] == '/') {
        if ((size_t)lstrlenW(name) + 1 > size) return FALSE;
        copy_w(out, size, name);
        return TRUE;
    }
    size_t a = (size_t)lstrlenW(dir), b = (size_t)lstrlenW(name);
    BOOL slash = a > 0 && dir[a - 1] != '\\';
    if (a + slash + b + 1 > size) return FALSE;
    copy_w(out, size, dir);
    if (slash) out[a++] = '\\';
    copy_w(out + a, size - a, name);
    return TRUE;
}

static void fill_list(struct ofs *st) {
    HWND list = GetDlgItem(st->dlg, lst1);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    SetDlgItemTextW(st->dlg, IDC_FOLDER, st->dir);
    WCHAR pattern[MAX_PATH];
    if (!join_path(pattern, MAX_PATH, st->dir, L"*")) return;
    WIN32_FIND_DATAW fd;
    WCHAR item[MAX_PATH + 1];
    /* Primero las carpetas, con \ al final, y luego los archivos del filtro. */
    for (int pass = 0; pass < 2; pass++) {
        HANDLE f = FindFirstFileW(pattern, &fd);
        if (f == INVALID_HANDLE_VALUE) return;
        do {
            if (fd.cFileName[0] == '.' && (fd.cFileName[1] == 0 || (fd.cFileName[1] == '.' && fd.cFileName[2] == 0)))
                continue;
            BOOL dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) continue;
            if (pass == 0 && dir) {
                copy_w(item, MAX_PATH, fd.cFileName);
                int n = lstrlenW(item);
                item[n] = '\\';
                item[n + 1] = 0;
                SendMessageW(list, LB_ADDSTRING, 0, (LPARAM)item);
            } else if (pass == 1 && !dir && (st->spec[0] == 0 || PathMatchSpecW(fd.cFileName, st->spec))) {
                SendMessageW(list, LB_ADDSTRING, 0, (LPARAM)fd.cFileName);
            }
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
}

static UINT notify_hook(struct ofs *st, UINT code) {
    if (st->child == NULL) return 0;
    OFNOTIFYW n;
    ZeroMemory(&n, sizeof(n));
    n.hdr.hwndFrom = st->dlg;
    n.hdr.idFrom = 0;
    n.hdr.code = code;
    n.lpOFN = st->ofn;
    SetWindowLongPtrW(st->child, DWLP_MSGRESULT, 0);
    LRESULT r = SendMessageW(st->child, WM_NOTIFY, 0, (LPARAM)&n);
    return r ? (UINT)GetWindowLongPtrW(st->child, DWLP_MSGRESULT) | (UINT)r : 0;
}

/* Lo que está escrito en la casilla Nombre, unido a la carpeta. */
static BOOL current_path(struct ofs *st, WCHAR *out, size_t size) {
    WCHAR name[MAX_PATH];
    GetDlgItemTextW(st->dlg, edt1, name, MAX_PATH);
    if (name[0] == 0) return FALSE;
    return join_path(out, size, st->dir, name);
}

static void go_to(struct ofs *st, const WCHAR *dir) {
    copy_w(st->dir, MAX_PATH, dir);
    fill_list(st);
    notify_hook(st, CDN_FOLDERCHANGE);
}

static void go_up(struct ofs *st) {
    WCHAR d[MAX_PATH];
    copy_w(d, MAX_PATH, st->dir);
    int n = lstrlenW(d);
    while (n > 3 && d[n - 1] == '\\') d[--n] = 0;
    if (n <= 3) return; /* Ya está en la raíz, como C:\. */
    WCHAR *s = StrRChrW(d, NULL, '\\');
    if (s == NULL) return;
    if (s == d + 2) s[1] = 0; else *s = 0;
    go_to(st, d);
}

static BOOL ask(struct ofs *st, const WCHAR *path, const WCHAR *text, UINT flags) {
    WCHAR msg[MAX_PATH + 96];
    wsprintfW(msg, L"%s\n\n%s", path, text);
    return MessageBoxW(st->dlg, msg, st->save ? L"Guardar como" : L"Abrir", flags) == IDYES;
}

static BOOL finish(struct ofs *st) {
    OPENFILENAMEW *o = st->ofn;
    WCHAR name[MAX_PATH], full[MAX_PATH];
    GetDlgItemTextW(st->dlg, edt1, name, MAX_PATH);
    StrTrimW(name, L" \"");
    if (name[0] == 0) return FALSE;
    if (has_wildcard(name)) { /* Escribir un patrón cambia el filtro. */
        copy_w(st->spec, MAX_PATH, name);
        SetDlgItemTextW(st->dlg, edt1, L"");
        fill_list(st);
        return FALSE;
    }
    if (!join_path(full, MAX_PATH, st->dir, name)) return FALSE;
    if (is_dir(full)) {
        SetDlgItemTextW(st->dlg, edt1, L"");
        go_to(st, full);
        return FALSE;
    }
    const WCHAR *ext = PathFindExtensionW(PathFindFileNameW(full));
    if (*ext == 0 && o->lpstrDefExt != NULL && o->lpstrDefExt[0] != 0 && (st->save || !exists(full))) {
        int n = lstrlenW(full);
        if (n + 1 + lstrlenW(o->lpstrDefExt) + 1 > MAX_PATH) return FALSE;
        full[n] = '.';
        copy_w(full + n + 1, (size_t)(MAX_PATH - n - 1), o->lpstrDefExt);
    }
    WCHAR parent[MAX_PATH];
    copy_w(parent, MAX_PATH, full);
    PathRemoveFileSpecW(parent);
    if ((o->Flags & OFN_PATHMUSTEXIST) && parent[0] && !is_dir(parent)) {
        ask(st, parent, L"No existe esa carpeta. Revisa el nombre.", MB_OK | MB_ICONWARNING);
        return FALSE;
    }
    if (!st->save && (o->Flags & OFN_FILEMUSTEXIST) && !exists(full)) {
        ask(st, full, L"No se encontró el archivo. Revisa el nombre.", MB_OK | MB_ICONWARNING);
        return FALSE;
    }
    if (st->save && (o->Flags & OFN_OVERWRITEPROMPT) && exists(full) &&
        !ask(st, full, L"Ese archivo ya existe. ¿Quieres reemplazarlo?", MB_YESNO | MB_ICONWARNING))
        return FALSE;
    copy_w(st->result, MAX_PATH, full);
    if (notify_hook(st, CDN_FILEOK)) return FALSE; /* El programa no lo aceptó. */
    return TRUE;
}

static LRESULT cdm(struct ofs *st, UINT msg, WPARAM wp, LPARAM lp) {
    WCHAR tmp[MAX_PATH];
    const WCHAR *src = NULL;
    switch (msg) {
    case CDM_GETSPEC:
        GetDlgItemTextW(st->dlg, edt1, tmp, MAX_PATH);
        src = tmp;
        break;
    case CDM_GETFILEPATH:
        if (!current_path(st, tmp, MAX_PATH)) copy_w(tmp, MAX_PATH, st->dir);
        src = tmp;
        break;
    case CDM_GETFOLDERPATH:
        src = st->dir;
        break;
    case CDM_SETCONTROLTEXT:
        SetDlgItemTextW(st->dlg, (int)wp, (LPCWSTR)lp);
        return TRUE;
    case CDM_HIDECONTROL:
        ShowWindow(GetDlgItem(st->dlg, (int)wp), SW_HIDE);
        return TRUE;
    case CDM_SETDEFEXT:
        return TRUE;
    default:
        return 0;
    }
    int n = lstrlenW(src);
    if (lp != 0 && wp > 0) copy_w((WCHAR *)lp, (size_t)wp, src);
    return n + 1;
}

/* Donde empieza el cuadro: la carpeta actual del programa, salvo que sea la
 * del sistema (C:\windows): entonces los documentos de la persona. */
static void start_dir(WCHAR *dir) {
    static const WCHAR *const docs[] = { L"C:\\usuarios\\usuario\\Documentos", L"C:\\documentos", L"C:\\" };
    GetCurrentDirectoryW(MAX_PATH, dir);
    WCHAR win[MAX_PATH];
    UINT n = GetWindowsDirectoryW(win, MAX_PATH);
    if (dir[0] != 0 && (n == 0 || n >= MAX_PATH || StrCmpNIW(dir, win, (int)n) != 0)) return;
    for (int i = 0; i < 3; i++) {
        if (is_dir(docs[i])) { copy_w(dir, MAX_PATH, docs[i]); return; }
    }
}

static INT_PTR CALLBACK file_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    struct ofs *st = (struct ofs *)GetWindowLongPtrW(h, DWLP_USER);
    if (msg == WM_INITDIALOG) {
        st = (struct ofs *)lp;
        SetWindowLongPtrW(h, DWLP_USER, (LONG_PTR)st);
        st->dlg = h;
        OPENFILENAMEW *o = st->ofn;
        /* Tipos de archivo. */
        HWND combo = GetDlgItem(h, cmb1);
        const WCHAR *f = o->lpstrFilter;
        while (f != NULL && *f) {
            SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)f);
            f += lstrlenW(f) + 1;
            if (*f == 0) break;
            f += lstrlenW(f) + 1;
        }
        DWORD idx = o->nFilterIndex ? o->nFilterIndex : 1;
        const WCHAR *spec = filter_spec(o->lpstrFilter, idx);
        if (spec == NULL) { idx = 1; spec = filter_spec(o->lpstrFilter, 1); }
        if (spec != NULL) SendMessageW(combo, CB_SETCURSEL, idx - 1, 0);
        copy_w(st->spec, MAX_PATH, spec != NULL ? spec : L"*.*");
        /* El nombre de partida: si es un patrón, es el filtro. */
        WCHAR start[MAX_PATH];
        copy_w(start, MAX_PATH, o->lpstrFile);
        if (has_wildcard(start)) {
            copy_w(st->spec, MAX_PATH, PathFindFileNameW(start));
            start[0] = 0;
        }
        if (o->lpstrInitialDir != NULL && is_dir(o->lpstrInitialDir)) copy_w(st->dir, MAX_PATH, o->lpstrInitialDir);
        else start_dir(st->dir);
        if (start[0] && (StrChrW(start, '\\') != NULL)) {
            WCHAR d[MAX_PATH];
            copy_w(d, MAX_PATH, start);
            PathRemoveFileSpecW(d);
            if (is_dir(d)) {
                copy_w(st->dir, MAX_PATH, d);
                copy_w(start, MAX_PATH, PathFindFileNameW(o->lpstrFile));
            }
        }
        if (o->lpstrTitle != NULL) SetWindowTextW(h, o->lpstrTitle);
        SetDlgItemTextW(h, edt1, start);
        SendDlgItemMessageW(h, edt1, EM_SETSEL, 0, -1);
        fill_list(st);
        SetFocus(GetDlgItem(h, edt1));
        return FALSE;
    }
    if (st == NULL) return FALSE;
    if (msg >= CDM_FIRST && msg <= CDM_LAST) {
        SetWindowLongPtrW(h, DWLP_MSGRESULT, cdm(st, msg, wp, lp));
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    WORD id = LOWORD(wp), code = HIWORD(wp);
    HWND list = GetDlgItem(h, lst1);
    WCHAR item[MAX_PATH + 1];
    switch (id) {
    case lst1: {
        int sel = (int)SendMessageW(list, LB_GETCURSEL, 0, 0);
        if (sel < 0 || SendMessageW(list, LB_GETTEXTLEN, sel, 0) >= MAX_PATH) return TRUE;
        SendMessageW(list, LB_GETTEXT, sel, (LPARAM)item);
        int n = lstrlenW(item);
        BOOL dir = n > 0 && item[n - 1] == '\\';
        if (code == LBN_SELCHANGE && !dir) {
            SetDlgItemTextW(h, edt1, item);
            notify_hook(st, CDN_SELCHANGE);
        } else if (code == LBN_DBLCLK) {
            if (dir) {
                WCHAR full[MAX_PATH];
                item[n - 1] = 0;
                if (join_path(full, MAX_PATH, st->dir, item)) go_to(st, full);
            } else {
                SetDlgItemTextW(h, edt1, item);
                if (finish(st)) EndDialog(h, IDOK);
            }
        }
        return TRUE;
    }
    case IDC_UP:
        go_up(st);
        return TRUE;
    case cmb1:
        if (code == CBN_SELCHANGE) {
            int sel = (int)SendDlgItemMessageW(h, cmb1, CB_GETCURSEL, 0, 0);
            const WCHAR *spec = sel >= 0 ? filter_spec(st->ofn->lpstrFilter, (DWORD)sel + 1) : NULL;
            if (spec != NULL) {
                copy_w(st->spec, MAX_PATH, spec);
                st->ofn->nFilterIndex = (DWORD)sel + 1;
                fill_list(st);
                notify_hook(st, CDN_TYPECHANGE);
            }
        }
        return TRUE;
    case IDOK:
        if (finish(st)) EndDialog(h, IDOK);
        return TRUE;
    case IDCANCEL:
        EndDialog(h, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

static INT_PTR CALLBACK empty_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    (void)h; (void)msg; (void)wp; (void)lp;
    return FALSE;
}

/* El hijo del programa (OFN_ENABLETEMPLATE / OFN_ENABLEHOOK) va debajo de
 * los controles propios, y el cuadro crece para que quepa. */
static void add_child(struct ofs *st) {
    OPENFILENAMEW *o = st->ofn;
    if (!(o->Flags & OFN_EXPLORER) || !(o->Flags & (OFN_ENABLEHOOK | OFN_ENABLETEMPLATE | OFN_ENABLETEMPLATEHANDLE)))
        return;
    DLGPROC proc = (o->Flags & OFN_ENABLEHOOK) && o->lpfnHook != NULL ? (DLGPROC)o->lpfnHook : empty_proc;
    if (o->Flags & OFN_ENABLETEMPLATEHANDLE) {
        st->child = CreateDialogIndirectParamW(NULL, (LPCDLGTEMPLATEW)o->hInstance, st->dlg, proc, (LPARAM)o);
    } else if (o->Flags & OFN_ENABLETEMPLATE) {
        st->child = CreateDialogParamW(o->hInstance, o->lpTemplateName, st->dlg, proc, (LPARAM)o);
    } else {
        struct tpl t;
        if (!tpl_begin(&t, DS_CONTROL | WS_CHILD | WS_VISIBLE, 0, 0, L"")) return;
        st->child = CreateDialogIndirectParamW(NULL, (LPCDLGTEMPLATEW)t.buf, st->dlg, proc, (LPARAM)o);
        release(t.buf);
    }
    if (st->child == NULL) return;
    RECT cr, wr, kr;
    GetClientRect(st->dlg, &cr);
    GetWindowRect(st->dlg, &wr);
    GetWindowRect(st->child, &kr);
    int kw = kr.right - kr.left, kh = kr.bottom - kr.top;
    SetWindowPos(st->child, NULL, 0, cr.bottom, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    int w = (kw > cr.right ? kw : cr.right) + (wr.right - wr.left) - cr.right;
    int hgt = (wr.bottom - wr.top) + kh;
    SetWindowPos(st->dlg, NULL, 0, 0, w, hgt, SWP_NOMOVE | SWP_NOZORDER);
    notify_hook(st, CDN_INITDONE);
}

static INT_PTR CALLBACK file_proc_outer(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    INT_PTR r = file_proc(h, msg, wp, lp);
    if (msg == WM_INITDIALOG) add_child((struct ofs *)lp);
    return r;
}

static BOOL file_dialog(OPENFILENAMEW *o, BOOL save) {
    last_error = 0;
    if (o == NULL || o->lpstrFile == NULL || o->nMaxFile == 0 || o->lStructSize < OPENFILENAME_SIZE_VERSION_400W) {
        last_error = CDERR_INITIALIZATION;
        return FALSE;
    }
    struct ofs *st = alloc(sizeof(*st));
    struct tpl t;
    if (st == NULL || !tpl_begin(&t, DS_MODALFRAME | WS_POPUP | WS_CAPTION | WS_SYSMENU, 220, 152,
                                 save ? L"Guardar como" : L"Abrir")) {
        release(st);
        last_error = CDERR_MEMALLOCFAILURE;
        return FALSE;
    }
    st->ofn = o;
    st->save = save;
    tpl_item(&t, C_STATIC, SS_LEFT, 5, 6, 36, 9, 0xffff, L"Carpeta:");
    tpl_item(&t, C_STATIC, SS_LEFT | SS_PATHELLIPSIS, 42, 6, 130, 9, IDC_FOLDER, L"");
    tpl_item(&t, C_BUTTON, BS_PUSHBUTTON | WS_TABSTOP, 176, 3, 39, 13, IDC_UP, L"Subir");
    tpl_item(&t, C_LISTBOX, LBS_NOTIFY | WS_VSCROLL | WS_BORDER | WS_TABSTOP, 5, 20, 210, 88, lst1, L"");
    tpl_item(&t, C_STATIC, SS_LEFT, 5, 116, 36, 9, stc3, L"Nombre:");
    tpl_item(&t, C_EDIT, ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 42, 114, 126, 12, edt1, L"");
    tpl_item(&t, C_STATIC, SS_LEFT, 5, 134, 36, 9, stc2, L"Tipo:");
    tpl_item(&t, C_COMBO, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 42, 132, 126, 60, cmb1, L"");
    tpl_item(&t, C_BUTTON, BS_DEFPUSHBUTTON | WS_TABSTOP, 172, 113, 43, 14, IDOK, save ? L"Guardar" : L"Abrir");
    tpl_item(&t, C_BUTTON, BS_PUSHBUTTON | WS_TABSTOP, 172, 131, 43, 14, IDCANCEL, L"Cancelar");
    INT_PTR r = t.bad ? -1 : DialogBoxIndirectParamW(NULL, (LPCDLGTEMPLATEW)t.buf, o->hwndOwner, file_proc_outer, (LPARAM)st);
    release(t.buf);
    BOOL ok = FALSE;
    if (r == IDOK) {
        size_t n = (size_t)lstrlenW(st->result);
        if (n + 1 > o->nMaxFile) {
            last_error = FNERR_BUFFERTOOSMALL;
            if (o->nMaxFile >= 2) *(WORD *)o->lpstrFile = (WORD)(n + 1);
        } else {
            copy_w(o->lpstrFile, o->nMaxFile, st->result);
            const WCHAR *name = PathFindFileNameW(o->lpstrFile);
            const WCHAR *ext = PathFindExtensionW(name);
            o->nFileOffset = (WORD)(name - o->lpstrFile);
            o->nFileExtension = (WORD)(*ext ? ext + 1 - o->lpstrFile : 0);
            if (o->lpstrFileTitle != NULL && o->nMaxFileTitle > 0) copy_w(o->lpstrFileTitle, o->nMaxFileTitle, name);
            ok = TRUE;
        }
    } else if (r == -1) {
        last_error = CDERR_DIALOGFAILURE;
    }
    release(st);
    return ok;
}

BOOL WINAPI GetOpenFileNameW(LPOPENFILENAMEW o) { return file_dialog(o, FALSE); }
BOOL WINAPI GetSaveFileNameW(LPOPENFILENAMEW o) { return file_dialog(o, TRUE); }

/* Versión A: sin gancho ni plantilla (necesitan la estructura A). */
static WCHAR *to_w(const char *s, int len) {
    if (s == NULL) return NULL;
    int n = MultiByteToWideChar(CP_ACP, 0, s, len, NULL, 0);
    WCHAR *w = alloc(((size_t)n + 2) * sizeof(WCHAR));
    if (w != NULL) MultiByteToWideChar(CP_ACP, 0, s, len, w, n);
    return w;
}

static int multi_len(const char *s) { /* Largo de una lista "a\0b\0\0" con los dos ceros. */
    int n = 0;
    if (s == NULL) return 0;
    while (s[n] || s[n + 1]) n++;
    return n + 2;
}

static BOOL file_dialog_a(OPENFILENAMEA *a, BOOL save) {
    if (a == NULL || a->lpstrFile == NULL || a->nMaxFile == 0) { last_error = CDERR_INITIALIZATION; return FALSE; }
    OPENFILENAMEW o;
    ZeroMemory(&o, sizeof(o));
    o.lStructSize = sizeof(o);
    o.hwndOwner = a->hwndOwner;
    o.Flags = a->Flags & ~(OFN_ENABLEHOOK | OFN_ENABLETEMPLATE | OFN_ENABLETEMPLATEHANDLE);
    o.nFilterIndex = a->nFilterIndex;
    WCHAR *filter = a->lpstrFilter ? to_w(a->lpstrFilter, multi_len(a->lpstrFilter)) : NULL;
    WCHAR *title = to_w(a->lpstrTitle, -1), *dir = to_w(a->lpstrInitialDir, -1), *def = to_w(a->lpstrDefExt, -1);
    WCHAR *file = alloc(MAX_PATH * sizeof(WCHAR));
    BOOL ok = FALSE;
    if (file != NULL) {
        MultiByteToWideChar(CP_ACP, 0, a->lpstrFile, -1, file, MAX_PATH - 1);
        o.lpstrFilter = filter; o.lpstrTitle = title; o.lpstrInitialDir = dir; o.lpstrDefExt = def;
        o.lpstrFile = file; o.nMaxFile = MAX_PATH;
        ok = file_dialog(&o, save);
        if (ok) {
            int n = WideCharToMultiByte(CP_ACP, 0, file, -1, NULL, 0, NULL, NULL);
            if (n > (int)a->nMaxFile) { last_error = FNERR_BUFFERTOOSMALL; ok = FALSE; }
            else {
                WideCharToMultiByte(CP_ACP, 0, file, -1, a->lpstrFile, (int)a->nMaxFile, NULL, NULL);
                const char *name = a->lpstrFile, *ext = NULL;
                for (const char *p = a->lpstrFile; *p; p++) if (*p == '\\' || *p == '/') name = p + 1;
                for (const char *p = name; *p; p++) if (*p == '.') ext = p + 1;
                a->nFileOffset = (WORD)(name - a->lpstrFile);
                a->nFileExtension = (WORD)(ext ? ext - a->lpstrFile : 0);
                a->nFilterIndex = o.nFilterIndex;
                if (a->lpstrFileTitle != NULL && a->nMaxFileTitle > 0)
                    lstrcpynA(a->lpstrFileTitle, name, (int)a->nMaxFileTitle);
            }
        }
    }
    release(filter); release(title); release(dir); release(def); release(file);
    return ok;
}

BOOL WINAPI GetOpenFileNameA(LPOPENFILENAMEA o) { return file_dialog_a(o, FALSE); }
BOOL WINAPI GetSaveFileNameA(LPOPENFILENAMEA o) { return file_dialog_a(o, TRUE); }

short WINAPI GetFileTitleW(LPCWSTR file, LPWSTR title, WORD size) {
    if (file == NULL || file[0] == 0) return -1;
    const WCHAR *name = PathFindFileNameW(file);
    if (name[0] == 0 || has_wildcard(name)) return -1;
    int n = lstrlenW(name);
    if (title == NULL || size < n + 1) return (short)(n + 1);
    copy_w(title, size, name);
    return 0;
}

short WINAPI GetFileTitleA(LPCSTR file, LPSTR title, WORD size) {
    if (file == NULL || file[0] == 0) return -1;
    const char *name = file;
    for (const char *p = file; *p; p++) if (*p == '\\' || *p == '/' || *p == ':') name = p + 1;
    int n = lstrlenA(name);
    if (n == 0) return -1;
    if (title == NULL || size < n + 1) return (short)(n + 1);
    lstrcpynA(title, name, size);
    return 0;
}

/* ---- Buscar y reemplazar (sin modo: avisan al dueño con FINDMSGSTRING) ---- */

static UINT find_msg(void) { return RegisterWindowMessageW(FINDMSGSTRINGW); }

static void find_send(HWND h, FINDREPLACEW *fr, DWORD what) {
    WCHAR tmp[256];
    GetDlgItemTextW(h, edt1, tmp, 256);
    copy_w(fr->lpstrFindWhat, fr->wFindWhatLen, tmp);
    if (fr->lpstrReplaceWith != NULL && fr->wReplaceWithLen > 0) {
        GetDlgItemTextW(h, edt2, tmp, 256);
        copy_w(fr->lpstrReplaceWith, fr->wReplaceWithLen, tmp);
    }
    fr->Flags &= ~(FR_FINDNEXT | FR_REPLACE | FR_REPLACEALL | FR_DIALOGTERM | FR_MATCHCASE | FR_DOWN);
    if (IsDlgButtonChecked(h, chx2)) fr->Flags |= FR_MATCHCASE;
    if (IsDlgButtonChecked(h, rad2) || GetDlgItem(h, rad2) == NULL) fr->Flags |= FR_DOWN;
    fr->Flags |= what;
    SendMessageW(fr->hwndOwner, find_msg(), 0, (LPARAM)fr);
}

static INT_PTR CALLBACK find_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    FINDREPLACEW *fr = (FINDREPLACEW *)GetWindowLongPtrW(h, DWLP_USER);
    if (msg == WM_INITDIALOG) {
        fr = (FINDREPLACEW *)lp;
        SetWindowLongPtrW(h, DWLP_USER, (LONG_PTR)fr);
        SetDlgItemTextW(h, edt1, fr->lpstrFindWhat);
        if (fr->lpstrReplaceWith != NULL) SetDlgItemTextW(h, edt2, fr->lpstrReplaceWith);
        CheckDlgButton(h, chx2, (fr->Flags & FR_MATCHCASE) ? BST_CHECKED : BST_UNCHECKED);
        CheckRadioButton(h, rad1, rad2, (fr->Flags & FR_DOWN) ? rad2 : rad1);
        if (fr->Flags & FR_HIDEMATCHCASE) ShowWindow(GetDlgItem(h, chx2), SW_HIDE);
        if (fr->Flags & FR_HIDEUPDOWN) { ShowWindow(GetDlgItem(h, rad1), SW_HIDE); ShowWindow(GetDlgItem(h, rad2), SW_HIDE); }
        SendDlgItemMessageW(h, edt1, EM_SETSEL, 0, -1);
        SetFocus(GetDlgItem(h, edt1));
        return FALSE;
    }
    if (fr == NULL || msg != WM_COMMAND) return FALSE;
    switch (LOWORD(wp)) {
    case IDOK: find_send(h, fr, FR_FINDNEXT); return TRUE;
    case psh1: find_send(h, fr, FR_REPLACE); return TRUE;
    case psh2: find_send(h, fr, FR_REPLACEALL); return TRUE;
    case IDCANCEL:
        fr->Flags &= ~(FR_FINDNEXT | FR_REPLACE | FR_REPLACEALL);
        fr->Flags |= FR_DIALOGTERM;
        SendMessageW(fr->hwndOwner, find_msg(), 0, (LPARAM)fr);
        DestroyWindow(h);
        return TRUE;
    }
    return FALSE;
}

static HWND find_dialog(FINDREPLACEW *fr, BOOL replace) {
    last_error = 0;
    if (fr == NULL || fr->lpstrFindWhat == NULL || fr->wFindWhatLen == 0 || !IsWindow(fr->hwndOwner) ||
        (replace && fr->lpstrReplaceWith == NULL)) {
        last_error = CDERR_INITIALIZATION;
        return NULL;
    }
    struct tpl t;
    if (!tpl_begin(&t, WS_POPUP | WS_CAPTION | WS_SYSMENU, 236, replace ? 74 : 44, replace ? L"Reemplazar" : L"Buscar")) {
        last_error = CDERR_MEMALLOCFAILURE;
        return NULL;
    }
    tpl_item(&t, C_STATIC, SS_LEFT, 5, 7, 52, 9, 0xffff, L"Buscar:");
    tpl_item(&t, C_EDIT, ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 58, 5, 108, 12, edt1, L"");
    int y = 22;
    if (replace) {
        tpl_item(&t, C_STATIC, SS_LEFT, 5, 24, 52, 9, 0xffff, L"Cambiar por:");
        tpl_item(&t, C_EDIT, ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 58, 22, 108, 12, edt2, L"");
        y = 40;
    }
    tpl_item(&t, C_BUTTON, BS_AUTOCHECKBOX | WS_TABSTOP, 5, replace ? y : y + 12, 100, 12, chx2, L"Mayúsculas");
    if (!replace) {
        tpl_item(&t, C_BUTTON, BS_AUTORADIOBUTTON | WS_TABSTOP, 5, y, 50, 12, rad1, L"Arriba");
        tpl_item(&t, C_BUTTON, BS_AUTORADIOBUTTON, 58, y, 50, 12, rad2, L"Abajo");
    }
    tpl_item(&t, C_BUTTON, BS_DEFPUSHBUTTON | WS_TABSTOP, 172, 4, 59, 14, IDOK, L"Buscar siguiente");
    if (replace) {
        tpl_item(&t, C_BUTTON, BS_PUSHBUTTON | WS_TABSTOP, 172, 21, 59, 14, psh1, L"Reemplazar");
        tpl_item(&t, C_BUTTON, BS_PUSHBUTTON | WS_TABSTOP, 172, 38, 59, 14, psh2, L"Reemplazar todo");
    }
    tpl_item(&t, C_BUTTON, BS_PUSHBUTTON | WS_TABSTOP, 172, replace ? 55 : 21, 59, 14, IDCANCEL, L"Cancelar");
    HWND h = t.bad ? NULL : CreateDialogIndirectParamW(NULL, (LPCDLGTEMPLATEW)t.buf, fr->hwndOwner, find_proc, (LPARAM)fr);
    release(t.buf);
    if (h == NULL) { last_error = CDERR_DIALOGFAILURE; return NULL; }
    ShowWindow(h, SW_SHOW);
    return h;
}

HWND WINAPI FindTextW(LPFINDREPLACEW fr) {
    if (fr != NULL) fr->lpstrReplaceWith = NULL;
    return find_dialog(fr, FALSE);
}

HWND WINAPI ReplaceTextW(LPFINDREPLACEW fr) { return find_dialog(fr, TRUE); }

/* ---- Elegir la letra ---- */

static const WCHAR *const faces[] = { L"MONE Letra", L"Consolas" };
static const int sizes[] = { 8, 9, 10, 11, 12, 14, 16, 18, 20, 24, 28, 36 };

static INT_PTR CALLBACK font_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    CHOOSEFONTW *cf = (CHOOSEFONTW *)GetWindowLongPtrW(h, DWLP_USER);
    if (msg == WM_INITDIALOG) {
        cf = (CHOOSEFONTW *)lp;
        SetWindowLongPtrW(h, DWLP_USER, (LONG_PTR)cf);
        LOGFONTW *lf = cf->lpLogFont;
        int face = 0;
        for (int i = 0; i < 2; i++) SendDlgItemMessageW(h, lst1, LB_ADDSTRING, 0, (LPARAM)faces[i]);
        if (lf != NULL && (cf->Flags & CF_INITTOLOGFONTSTRUCT) &&
            ((lf->lfPitchAndFamily & 3) == FIXED_PITCH || StrStrIW(lf->lfFaceName, L"Cons") || StrStrIW(lf->lfFaceName, L"Cour") ||
             StrStrIW(lf->lfFaceName, L"Lucida Console") || StrStrIW(lf->lfFaceName, L"Mono")))
            face = 1;
        SendDlgItemMessageW(h, lst1, LB_SETCURSEL, face, 0);
        SendDlgItemMessageW(h, lst2, LB_ADDSTRING, 0, (LPARAM)L"Normal");
        SendDlgItemMessageW(h, lst2, LB_ADDSTRING, 0, (LPARAM)L"Negrita");
        SendDlgItemMessageW(h, lst2, LB_SETCURSEL, lf != NULL && lf->lfWeight >= FW_SEMIBOLD, 0);
        int pt = 10;
        if (lf != NULL && (cf->Flags & CF_INITTOLOGFONTSTRUCT) && lf->lfHeight != 0)
            pt = MulDiv(lf->lfHeight < 0 ? -lf->lfHeight : lf->lfHeight, 72, 96);
        int best = 0;
        WCHAR num[8];
        for (int i = 0; i < (int)(sizeof(sizes) / sizeof(sizes[0])); i++) {
            wsprintfW(num, L"%d", sizes[i]);
            SendDlgItemMessageW(h, lst3, LB_ADDSTRING, 0, (LPARAM)num);
            if (sizes[i] <= pt) best = i;
        }
        SendDlgItemMessageW(h, lst3, LB_SETCURSEL, best, 0);
        return TRUE;
    }
    if (cf == NULL || msg != WM_COMMAND) return FALSE;
    if (LOWORD(wp) == IDOK) {
        int face = (int)SendDlgItemMessageW(h, lst1, LB_GETCURSEL, 0, 0);
        int bold = (int)SendDlgItemMessageW(h, lst2, LB_GETCURSEL, 0, 0);
        int s = (int)SendDlgItemMessageW(h, lst3, LB_GETCURSEL, 0, 0);
        if (face < 0 || face > 1) face = 0;
        if (s < 0 || s >= (int)(sizeof(sizes) / sizeof(sizes[0]))) s = 2;
        LOGFONTW *lf = cf->lpLogFont;
        if (lf != NULL) {
            ZeroMemory(lf, sizeof(*lf));
            lf->lfHeight = -MulDiv(sizes[s], 96, 72);
            lf->lfWeight = bold == 1 ? FW_BOLD : FW_NORMAL;
            lf->lfCharSet = DEFAULT_CHARSET;
            lf->lfPitchAndFamily = face == 1 ? FIXED_PITCH | FF_MODERN : VARIABLE_PITCH | FF_SWISS;
            copy_w(lf->lfFaceName, LF_FACESIZE, faces[face]);
        }
        cf->iPointSize = sizes[s] * 10;
        cf->nFontType = (WORD)(SCREEN_FONTTYPE | (bold == 1 ? BOLD_FONTTYPE : REGULAR_FONTTYPE));
        EndDialog(h, IDOK);
        return TRUE;
    }
    if (LOWORD(wp) == IDCANCEL) { EndDialog(h, IDCANCEL); return TRUE; }
    return FALSE;
}

BOOL WINAPI ChooseFontW(LPCHOOSEFONTW cf) {
    last_error = 0;
    if (cf == NULL || cf->lStructSize < sizeof(*cf) || cf->lpLogFont == NULL) { last_error = CDERR_INITIALIZATION; return FALSE; }
    struct tpl t;
    if (!tpl_begin(&t, DS_MODALFRAME | WS_POPUP | WS_CAPTION | WS_SYSMENU, 200, 110, L"Letra")) {
        last_error = CDERR_MEMALLOCFAILURE;
        return FALSE;
    }
    tpl_item(&t, C_STATIC, SS_LEFT, 5, 4, 80, 9, stc1, L"Letra:");
    tpl_item(&t, C_LISTBOX, WS_VSCROLL | WS_BORDER | WS_TABSTOP, 5, 15, 80, 70, lst1, L"");
    tpl_item(&t, C_STATIC, SS_LEFT, 90, 4, 50, 9, stc2, L"Estilo:");
    tpl_item(&t, C_LISTBOX, WS_BORDER | WS_TABSTOP, 90, 15, 50, 70, lst2, L"");
    tpl_item(&t, C_STATIC, SS_LEFT, 145, 4, 50, 9, stc3, L"Tamaño:");
    tpl_item(&t, C_LISTBOX, WS_VSCROLL | WS_BORDER | WS_TABSTOP, 145, 15, 50, 70, lst3, L"");
    tpl_item(&t, C_BUTTON, BS_DEFPUSHBUTTON | WS_TABSTOP, 90, 91, 50, 14, IDOK, L"Aceptar");
    tpl_item(&t, C_BUTTON, BS_PUSHBUTTON | WS_TABSTOP, 145, 91, 50, 14, IDCANCEL, L"Cancelar");
    INT_PTR r = t.bad ? -1 : DialogBoxIndirectParamW(NULL, (LPCDLGTEMPLATEW)t.buf, cf->hwndOwner, font_proc, (LPARAM)cf);
    release(t.buf);
    if (r == -1) last_error = CDERR_DIALOGFAILURE;
    return r == IDOK;
}

/* ---- Imprimir: MONE aún no tiene impresoras ---- */

static void no_printer(HWND owner) {
    MessageBoxW(owner, L"MONE todavía no tiene impresoras.\nPronto se podrá imprimir.", L"Imprimir",
                MB_OK | MB_ICONINFORMATION);
    last_error = PDERR_NODEFAULTPRN;
}

BOOL WINAPI PrintDlgW(LPPRINTDLGW pd) {
    if (pd == NULL) { last_error = CDERR_INITIALIZATION; return FALSE; }
    if (!(pd->Flags & PD_RETURNDEFAULT)) no_printer(pd->hwndOwner);
    else last_error = PDERR_NODEFAULTPRN;
    return FALSE;
}

BOOL WINAPI PrintDlgA(LPPRINTDLGA pd) {
    if (pd == NULL) { last_error = CDERR_INITIALIZATION; return FALSE; }
    if (!(pd->Flags & PD_RETURNDEFAULT)) no_printer(pd->hwndOwner);
    else last_error = PDERR_NODEFAULTPRN;
    return FALSE;
}

BOOL WINAPI PageSetupDlgW(LPPAGESETUPDLGW ps) {
    if (ps == NULL) { last_error = CDERR_INITIALIZATION; return FALSE; }
    if (!(ps->Flags & PSD_RETURNDEFAULT)) no_printer(ps->hwndOwner);
    else last_error = PDERR_NODEFAULTPRN;
    return FALSE;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst; (void)reason; (void)reserved;
    return TRUE;
}
