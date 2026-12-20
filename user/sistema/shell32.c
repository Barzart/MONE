/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* shell32.dll mínima de MONE: buscar el programa de un archivo, saber si un
 * .exe es de consola, borrar carpetas completas (cmd.exe), los íconos del
 * sistema y las carpetas especiales (administradores de archivos como el
 * de 7-Zip). Se reemplazará por la shell32.dll completa de Wine cuando MONE
 * tenga COM. */
#define SHSTDAPI_(t) t WINAPI
#define SHSTDAPI HRESULT WINAPI
#define SHDOCAPI_(t) t WINAPI
#define SHDOCAPI HRESULT WINAPI
#define WINSHELLAPI
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commctrl.h>
#include "minic.h"

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst; (void)reason; (void)reserved;
    return TRUE;
}

static BOOL ends_with_ci(LPCWSTR s, LPCWSTR end) {
    int ls = lstrlenW(s), le = lstrlenW(end);
    return ls >= le && CompareStringOrdinal(s + ls - le, le, end, le, TRUE) == CSTR_EQUAL;
}

/* Sin asociaciones de archivos todavía: solo los programas se abren solos. */
HINSTANCE WINAPI FindExecutableW(LPCWSTR file, LPCWSTR dir, LPWSTR result) {
    (void)dir;
    if (result == NULL) return (HINSTANCE)SE_ERR_OOM;
    result[0] = 0;
    if (file == NULL) return (HINSTANCE)SE_ERR_FNF;
    DWORD attr = GetFileAttributesW(file);
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) return (HINSTANCE)SE_ERR_FNF;
    if (!ends_with_ci(file, L".exe") && !ends_with_ci(file, L".com")) return (HINSTANCE)SE_ERR_NOASSOC;
    if (lstrlenW(file) >= MAX_PATH) return (HINSTANCE)SE_ERR_FNF;
    lstrcpyW(result, file);
    return (HINSTANCE)42;
}

/* Tipo de programa como lo da SHGFI_EXETYPE: 'PE' con la versión de
 * Windows en la parte alta si es gráfico, o 'PE' solo si es de consola. */
static DWORD exe_type(LPCWSTR path) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS64 nt;
    DWORD got = 0, result = 0;
    if (ReadFile(h, &dos, sizeof(dos), &got, NULL) && got == sizeof(dos) && dos.e_magic == IMAGE_DOS_SIGNATURE
        && dos.e_lfanew > 0 && dos.e_lfanew < 0x10000000
        && SetFilePointer(h, dos.e_lfanew, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER
        && ReadFile(h, &nt, sizeof(nt), &got, NULL) && got >= offsetof(IMAGE_NT_HEADERS64, OptionalHeader.Subsystem) + 2
        && nt.Signature == IMAGE_NT_SIGNATURE) {
        /* Subsystem está en el mismo lugar en las cabeceras de 32 y 64 bits. */
        WORD sub = nt.OptionalHeader.Subsystem;
        WORD ver = (WORD)((nt.OptionalHeader.MajorSubsystemVersion << 8) | nt.OptionalHeader.MinorSubsystemVersion);
        result = sub == IMAGE_SUBSYSTEM_WINDOWS_CUI ? 0x4550 : MAKELONG(0x4550, ver);
    }
    CloseHandle(h);
    return result;
}

/* ---- Íconos del sistema ----
 * Una lista de imágenes (de comctl32) con los íconos de MONE, dibujados con
 * figuras simples: archivo, carpeta, programa, archivo comprimido, texto,
 * unidad de disco e imagen. SHGetFileInfo con SHGFI_SYSICONINDEX da su
 * número y la lista misma, como en Windows. */

enum { ICON_FILE, ICON_FOLDER, ICON_EXE, ICON_ARCHIVE, ICON_TEXT, ICON_DRIVE, ICON_PICTURE, ICON_COUNT };

static HIMAGELIST sys_small, sys_large;

static void px_box(DWORD *p, int s, int l, int t, int r, int b, DWORD c) {
    for (int y = t; y < b; y++) {
        for (int x = l; x < r; x++) if (x >= 0 && y >= 0 && x < s && y < s) p[y * s + x] = c;
    }
}

/* Contorno de un rectángulo de un punto. */
static void px_frame(DWORD *p, int s, int l, int t, int r, int b, DWORD c) {
    px_box(p, s, l, t, r, t + 1, c);
    px_box(p, s, l, b - 1, r, b, c);
    px_box(p, s, l, t, l + 1, b, c);
    px_box(p, s, r - 1, t, r, b, c);
}

/* Hoja de papel con la esquina doblada; devuelve el ancho de la unidad. */
static int paper(DWORD *p, int s) {
    int u = s / 16;
    px_box(p, s, 3 * u, 1 * u, 13 * u, 15 * u, 0xfffdfdfeu);
    px_frame(p, s, 3 * u, 1 * u, 13 * u, 15 * u, 0xff8a94a3u);
    px_box(p, s, 10 * u, 1 * u, 13 * u, 4 * u, 0x00000000u);
    px_box(p, s, 10 * u, 1 * u, 10 * u + 1, 4 * u, 0xff8a94a3u);
    px_box(p, s, 10 * u, 4 * u - 1, 13 * u, 4 * u, 0xff8a94a3u);
    px_box(p, s, 10 * u + 1, 1 * u + 1, 13 * u - 1, 4 * u - 1, 0xffe3e7ecu);
    return u;
}

static void draw_icon(DWORD *p, int s, int kind) {
    for (int i = 0; i < s * s; i++) p[i] = 0;
    int u = s / 16;
    switch (kind) {
    case ICON_FOLDER:
        px_box(p, s, 1 * u, 3 * u, 7 * u, 5 * u, 0xffe2a93bu);
        px_box(p, s, 1 * u, 4 * u, 15 * u, 14 * u, 0xffe9b949u);
        px_box(p, s, 1 * u, 6 * u, 15 * u, 14 * u, 0xfff6cd5bu);
        px_frame(p, s, 1 * u, 4 * u, 15 * u, 14 * u, 0xffc99227u);
        break;
    case ICON_EXE:
        px_box(p, s, 1 * u, 3 * u, 15 * u, 13 * u, 0xfffdfdfeu);
        px_box(p, s, 1 * u, 3 * u, 15 * u, 5 * u, 0xff2f6fdcu);
        px_frame(p, s, 1 * u, 3 * u, 15 * u, 13 * u, 0xff2a5bb5u);
        px_box(p, s, 3 * u, 7 * u, 8 * u, 8 * u, 0xff9aa4b2u);
        px_box(p, s, 3 * u, 9 * u, 11 * u, 10 * u, 0xff9aa4b2u);
        break;
    case ICON_ARCHIVE:
        paper(p, s);
        px_box(p, s, 3 * u + 1, 6 * u, 13 * u - 1, 11 * u, 0xff7d5bd6u);
        for (int y = 1 * u + 1; y < 15 * u - 1; y += 2 * (u > 0 ? u : 1)) px_box(p, s, 7 * u, y, 9 * u, y + u, 0xff5b6676u);
        px_box(p, s, 7 * u, 7 * u, 9 * u, 10 * u, 0xffffd166u);
        break;
    case ICON_TEXT:
        paper(p, s);
        for (int k = 0; k < 4; k++) px_box(p, s, 5 * u, (6 + 2 * k) * u, (k == 3 ? 9 : 11) * u, (6 + 2 * k) * u + (u > 1 ? u / 2 + 1 : 1), 0xff9aa4b2u);
        break;
    case ICON_DRIVE:
        px_box(p, s, 1 * u, 5 * u, 15 * u, 12 * u, 0xffd5dae1u);
        px_frame(p, s, 1 * u, 5 * u, 15 * u, 12 * u, 0xff7a8493u);
        px_box(p, s, 2 * u, 10 * u, 14 * u, 11 * u, 0xffb7bfca);
        px_box(p, s, 12 * u, 7 * u, 13 * u + (u > 1 ? u : 1), 8 * u + (u > 1 ? u : 1), 0xff35c46au);
        break;
    case ICON_PICTURE:
        paper(p, s);
        px_box(p, s, 4 * u, 6 * u, 12 * u, 13 * u, 0xff8fc9f5u);
        px_box(p, s, 4 * u, 10 * u, 12 * u, 13 * u, 0xff5cb85cu);
        px_box(p, s, 9 * u, 7 * u, 11 * u, 9 * u, 0xffffd166u);
        break;
    default:
        paper(p, s);
        break;
    }
}

static HIMAGELIST make_list(int size) {
    HIMAGELIST il = ImageList_Create(size, size, ILC_COLOR32 | ILC_MASK, ICON_COUNT, 4);
    if (il == NULL) return NULL;
    BITMAPINFO bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = size * ICON_COUNT;
    bi.bmiHeader.biHeight = -size;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    DWORD *bits = NULL;
    HBITMAP bmp = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
    DWORD *one = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)size * size * 4);
    if (bmp != NULL && bits != NULL && one != NULL) {
        for (int k = 0; k < ICON_COUNT; k++) {
            draw_icon(one, size, k);
            for (int y = 0; y < size; y++) {
                for (int x = 0; x < size; x++) bits[(SIZE_T)y * size * ICON_COUNT + k * size + x] = one[y * size + x];
            }
        }
        ImageList_Add(il, bmp, NULL);
    }
    if (one != NULL) HeapFree(GetProcessHeap(), 0, one);
    if (bmp != NULL) DeleteObject(bmp);
    return il;
}

static HIMAGELIST system_list(BOOL small) {
    if (small) {
        if (sys_small == NULL) sys_small = make_list(16);
        return sys_small;
    }
    if (sys_large == NULL) sys_large = make_list(32);
    return sys_large;
}

static int icon_for(LPCWSTR path, DWORD attrs) {
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
        int n = lstrlenW(path);
        /* "C:\" o "C:": una unidad. */
        if ((n == 2 || n == 3) && path[1] == ':') return ICON_DRIVE;
        return ICON_FOLDER;
    }
    static const LPCWSTR archives[] = { L".7z", L".zip", L".rar", L".tar", L".gz", L".tgz", L".bz2", L".xz", L".zst",
                                        L".cab", L".iso", L".wim", L".lzma", L".arj", L".z", L".001" };
    static const LPCWSTR texts[] = { L".txt", L".md", L".ini", L".log", L".csv", L".xml", L".json", L".c", L".h" };
    static const LPCWSTR pictures[] = { L".bmp", L".png", L".jpg", L".jpeg", L".gif", L".ico", L".svg", L".webp" };
    if (ends_with_ci(path, L".exe") || ends_with_ci(path, L".com") || ends_with_ci(path, L".elf")) return ICON_EXE;
    for (unsigned i = 0; i < sizeof(archives) / sizeof(archives[0]); i++) if (ends_with_ci(path, archives[i])) return ICON_ARCHIVE;
    for (unsigned i = 0; i < sizeof(texts) / sizeof(texts[0]); i++) if (ends_with_ci(path, texts[i])) return ICON_TEXT;
    for (unsigned i = 0; i < sizeof(pictures) / sizeof(pictures[0]); i++) if (ends_with_ci(path, pictures[i])) return ICON_PICTURE;
    return ICON_FILE;
}

static void type_name(LPCWSTR path, DWORD attrs, WCHAR *out) {
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) { lstrcpyW(out, L"Carpeta de archivos"); return; }
    LPCWSTR dot = NULL;
    for (LPCWSTR p = path; *p; p++) {
        if (*p == '.') dot = p;
        else if (*p == '\\' || *p == '/') dot = NULL;
    }
    if (dot == NULL || !dot[1] || lstrlenW(dot) > 16) { lstrcpyW(out, L"Archivo"); return; }
    WCHAR ext[20];
    lstrcpynW(ext, dot + 1, 20);
    CharUpperW(ext);
    wsprintfW(out, L"Archivo %s", ext);
}

DWORD_PTR WINAPI SHGetFileInfoW(LPCWSTR path, DWORD attrs, SHFILEINFOW *info, UINT size, UINT flags) {
    BOOL have = info != NULL && size >= sizeof(*info);
    if (path == NULL) return 0;
    if (flags & SHGFI_EXETYPE) return exe_type(path);
    if (flags & SHGFI_PIDL) return 0; /* Sin listas de identificadores de la shell todavía. */
    if (!(flags & SHGFI_USEFILEATTRIBUTES)) {
        DWORD a = GetFileAttributesW(path);
        if (a == INVALID_FILE_ATTRIBUTES) {
            if (path[0] != 0) return 0;
            a = FILE_ATTRIBUTE_DIRECTORY;
        }
        attrs = a;
    }
    if (have) {
        if (flags & SHGFI_ATTRIBUTES) info->dwAttributes = (attrs & FILE_ATTRIBUTE_DIRECTORY) ? 0x20000000 /* SFGAO_FOLDER */ : 0;
        if (flags & (SHGFI_SYSICONINDEX | SHGFI_ICON)) info->iIcon = icon_for(path, attrs);
        if (flags & SHGFI_ICON) info->hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
        if (flags & SHGFI_TYPENAME) type_name(path, attrs, info->szTypeName);
        if (flags & SHGFI_DISPLAYNAME) {
            LPCWSTR name = path;
            for (LPCWSTR p = path; *p; p++) if ((*p == '\\' || *p == '/') && p[1]) name = p + 1;
            lstrcpynW(info->szDisplayName, name, MAX_PATH);
        }
    }
    if (flags & SHGFI_SYSICONINDEX) return (DWORD_PTR)system_list((flags & SHGFI_SMALLICON) != 0);
    return 1;
}

DWORD_PTR WINAPI SHGetFileInfoA(LPCSTR path, DWORD attrs, SHFILEINFOA *info, UINT size, UINT flags) {
    WCHAR wpath[MAX_PATH];
    if (path == NULL) return 0;
    MultiByteToWideChar(CP_ACP, 0, path, -1, wpath, MAX_PATH);
    wpath[MAX_PATH - 1] = 0;
    SHFILEINFOW w;
    ZeroMemory(&w, sizeof(w));
    DWORD_PTR r = SHGetFileInfoW(wpath, attrs, &w, sizeof(w), flags);
    if (info != NULL && size >= sizeof(*info)) {
        info->hIcon = w.hIcon;
        info->iIcon = w.iIcon;
        info->dwAttributes = w.dwAttributes;
        WideCharToMultiByte(CP_ACP, 0, w.szDisplayName, -1, info->szDisplayName, MAX_PATH, NULL, NULL);
        WideCharToMultiByte(CP_ACP, 0, w.szTypeName, -1, info->szTypeName, 80, NULL, NULL);
    }
    return r;
}

UINT WINAPI ExtractIconExW(LPCWSTR file, int index, HICON *large, HICON *small, UINT n) {
    (void)file; (void)index; (void)n;
    if (large != NULL) *large = NULL;
    if (small != NULL) *small = NULL;
    return 0;
}

void WINAPI SHChangeNotify(LONG event, UINT flags, LPCVOID a, LPCVOID b) { (void)event; (void)flags; (void)a; (void)b; }

/* ---- Carpetas especiales ----
 * Una "lista de identificadores" (PIDL) de MONE guarda la ruta misma:
 * [largo][ruta en UTF-16 con su 0] y un largo 0 al final. */

static LPITEMIDLIST pidl_from_path(LPCWSTR path) {
    int n = lstrlenW(path);
    if (n > MAX_PATH) return NULL;
    USHORT cb = (USHORT)(sizeof(USHORT) + ((SIZE_T)n + 1) * sizeof(WCHAR));
    BYTE *p = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)cb + sizeof(USHORT));
    if (p == NULL) return NULL;
    CopyMemory(p, &cb, sizeof(cb));
    CopyMemory(p + sizeof(USHORT), path, ((SIZE_T)n + 1) * sizeof(WCHAR));
    return (LPITEMIDLIST)p;
}

static BOOL special_path(int csidl, LPWSTR out) {
    switch (csidl & 0xff) {
    case CSIDL_DESKTOP: case CSIDL_DESKTOPDIRECTORY: case CSIDL_PERSONAL:
    case CSIDL_COMMON_DOCUMENTS: case CSIDL_COMMON_DESKTOPDIRECTORY:
        lstrcpyW(out, L"C:\\documentos");
        return TRUE;
    case CSIDL_WINDOWS: case CSIDL_SYSTEM: case CSIDL_SYSTEMX86:
        lstrcpyW(out, L"C:\\sistema");
        return TRUE;
    case CSIDL_PROGRAM_FILES: case CSIDL_PROGRAM_FILESX86: case CSIDL_PROGRAMS: case CSIDL_COMMON_PROGRAMS:
        lstrcpyW(out, L"C:\\programas");
        return TRUE;
    case CSIDL_APPDATA: case CSIDL_LOCAL_APPDATA: case CSIDL_COMMON_APPDATA:
        lstrcpyW(out, L"C:\\sistema\\datos");
        return TRUE;
    case CSIDL_DRIVES:
        lstrcpyW(out, L"C:\\");
        return TRUE;
    default:
        return FALSE;
    }
}

BOOL WINAPI SHGetSpecialFolderPathW(HWND h, LPWSTR out, int csidl, BOOL create) {
    (void)h;
    if (out == NULL || !special_path(csidl, out)) return FALSE;
    if (create) CreateDirectoryW(out, NULL);
    return TRUE;
}

BOOL WINAPI SHGetSpecialFolderPathA(HWND h, LPSTR out, int csidl, BOOL create) {
    WCHAR w[MAX_PATH];
    if (out == NULL || !SHGetSpecialFolderPathW(h, w, csidl, create)) return FALSE;
    WideCharToMultiByte(CP_ACP, 0, w, -1, out, MAX_PATH, NULL, NULL);
    return TRUE;
}

HRESULT WINAPI SHGetSpecialFolderLocation(HWND h, int csidl, LPITEMIDLIST *out) {
    (void)h;
    if (out == NULL) return E_INVALIDARG;
    *out = NULL;
    WCHAR path[MAX_PATH];
    if (!special_path(csidl, path)) return E_INVALIDARG;
    *out = pidl_from_path(path);
    return *out != NULL ? S_OK : E_OUTOFMEMORY;
}

BOOL WINAPI SHGetPathFromIDListW(LPCITEMIDLIST pidl, LPWSTR out) {
    if (pidl == NULL || out == NULL) return FALSE;
    USHORT cb;
    CopyMemory(&cb, pidl, sizeof(cb));
    if (cb <= sizeof(USHORT) + sizeof(WCHAR) || cb > sizeof(USHORT) + (MAX_PATH + 1) * sizeof(WCHAR)) return FALSE;
    lstrcpynW(out, (LPCWSTR)((const BYTE *)pidl + sizeof(USHORT)), MAX_PATH);
    return TRUE;
}

/* La carpeta "Escritorio" como objeto COM todavía no existe. */
HRESULT WINAPI SHGetDesktopFolder(IShellFolder **out) {
    if (out == NULL) return E_INVALIDARG;
    *out = NULL;
    return E_NOTIMPL;
}

/* Elegir una carpeta: un cuadro sencillo donde se escribe la ruta. */
LPITEMIDLIST WINAPI SHBrowseForFolderW(LPBROWSEINFOW bi) {
    if (bi == NULL) return NULL;
    MessageBoxW(bi->hwndOwner, L"Elegir carpeta todavía no está en MONE: escribe la ruta en el cuadro.",
                bi->lpszTitle != NULL ? bi->lpszTitle : L"Carpeta", MB_OK | MB_ICONINFORMATION);
    return NULL;
}

void WINAPI ILFree(LPITEMIDLIST pidl) { if (pidl != NULL) HeapFree(GetProcessHeap(), 0, pidl); }

/* Abrir documentos necesita asociaciones de archivos, que aún no hay. */
BOOL WINAPI ShellExecuteExW(SHELLEXECUTEINFOW *sei) {
    if (sei == NULL || sei->cbSize < sizeof(*sei)) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    sei->hInstApp = (HINSTANCE)SE_ERR_NOASSOC;
    sei->hProcess = NULL;
    SetLastError(ERROR_NO_ASSOCIATION);
    return FALSE;
}

HINSTANCE WINAPI ShellExecuteW(HWND w, LPCWSTR op, LPCWSTR file, LPCWSTR params, LPCWSTR dir, INT show) {
    SHELLEXECUTEINFOW sei;
    ZeroMemory(&sei, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.hwnd = w; sei.lpVerb = op; sei.lpFile = file; sei.lpParameters = params;
    sei.lpDirectory = dir; sei.nShow = show;
    ShellExecuteExW(&sei);
    return sei.hInstApp;
}

/* Borra un archivo o una carpeta con todo lo que tiene. No entra en los
 * enlaces (puntos de reanálisis): se borra el enlace, no lo que apunta,
 * para no salir nunca de la carpeta pedida. */
static DWORD delete_tree(LPWSTR path, int len, int depth) {
    DWORD attr = GetFileAttributesW(path);
    if (attr == INVALID_FILE_ATTRIBUTES) return GetLastError();
    if (attr & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(path, attr & ~FILE_ATTRIBUTE_READONLY);
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY))
        return DeleteFileW(path) ? 0 : GetLastError();
    if (!(attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        if (depth > 64 || len + 3 >= 32767) return ERROR_FILENAME_EXCED_RANGE;
        lstrcpyW(path + len, L"\\*");
        WIN32_FIND_DATAW fd;
        HANDLE f = FindFirstFileW(path, &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do {
                if (lstrcmpW(fd.cFileName, L".") == 0 || lstrcmpW(fd.cFileName, L"..") == 0) continue;
                int n = lstrlenW(fd.cFileName);
                if (len + 1 + n >= 32767) { FindClose(f); path[len] = 0; return ERROR_FILENAME_EXCED_RANGE; }
                path[len] = '\\';
                lstrcpyW(path + len + 1, fd.cFileName);
                DWORD err = delete_tree(path, len + 1 + n, depth + 1);
                if (err) { FindClose(f); path[len] = 0; return err; }
            } while (FindNextFileW(f, &fd));
            FindClose(f);
        }
        path[len] = 0;
    }
    return RemoveDirectoryW(path) ? 0 : GetLastError();
}

int WINAPI SHFileOperationW(SHFILEOPSTRUCTW *op) {
    if (op == NULL || op->pFrom == NULL) return ERROR_INVALID_PARAMETER;
    op->fAnyOperationsAborted = FALSE;
    if (op->wFunc != FO_DELETE) return ERROR_CALL_NOT_IMPLEMENTED;
    WCHAR *path = HeapAlloc(GetProcessHeap(), 0, 32768 * sizeof(WCHAR));
    if (path == NULL) return ERROR_NOT_ENOUGH_MEMORY;
    DWORD err = 0;
    /* pFrom es una lista de nombres separados por \0 y terminada en \0\0. */
    for (LPCWSTR p = op->pFrom; *p && err == 0; p += lstrlenW(p) + 1) {
        int len = lstrlenW(p);
        if (len >= 32760) { err = ERROR_FILENAME_EXCED_RANGE; break; }
        lstrcpyW(path, p);
        while (len > 3 && path[len - 1] == '\\') path[--len] = 0;
        err = delete_tree(path, len, 0);
    }
    HeapFree(GetProcessHeap(), 0, path);
    if (err) SetLastError(err);
    return (int)err;
}

/* ---- Arrastrar archivos a una ventana: todavía no hay ---- */

void WINAPI DragAcceptFiles(HWND h, BOOL accept) { (void)h; (void)accept; }
void WINAPI DragFinish(HDROP drop) { (void)drop; }

UINT WINAPI DragQueryFileW(HDROP drop, UINT i, LPWSTR out, UINT n) {
    (void)drop; (void)i;
    if (out != NULL && n > 0) out[0] = 0;
    return 0;
}

BOOL WINAPI DragQueryPoint(HDROP drop, POINT *p) {
    (void)drop;
    if (p != NULL) p->x = p->y = 0;
    return FALSE;
}

/* "Acerca de" de un programa: un cuadro con su nombre y el de MONE. */
INT WINAPI ShellAboutW(HWND h, LPCWSTR app, LPCWSTR other, HICON icon) {
    (void)icon;
    WCHAR text[600];
    WCHAR name[128];
    int n = 0;
    /* app puede ser "Título#Nombre": se usa lo que va después del #. */
    LPCWSTR p = app != NULL ? app : L"";
    for (LPCWSTR q = p; *q; q++) if (*q == '#') { p = q + 1; break; }
    while (p[n] && n < 127) { name[n] = p[n]; n++; }
    name[n] = 0;
    wsprintfW(text, L"%s\n\nFunciona en MONE, sistema operativo libre.\n%s", name, other != NULL ? other : L"");
    return MessageBoxW(h, text, name[0] ? name : L"MONE", MB_OK | MB_ICONINFORMATION);
}

INT WINAPI ShellAboutA(HWND h, LPCSTR app, LPCSTR other, HICON icon) {
    WCHAR a[128], o[256];
    MultiByteToWideChar(CP_ACP, 0, app != NULL ? app : "", -1, a, 128);
    MultiByteToWideChar(CP_ACP, 0, other != NULL ? other : "", -1, o, 256);
    a[127] = 0;
    o[255] = 0;
    return ShellAboutW(h, a, o, icon);
}
