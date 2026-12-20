/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* shell32.dll mínima de MONE, con lo que usan los programas de consola como
 * cmd.exe: buscar el programa de un archivo, saber si un .exe es de consola
 * y borrar carpetas completas. Cuando MONE tenga escritorio se reemplaza por
 * la shell32.dll completa de Wine. */
#define SHSTDAPI_(t) t WINAPI
#define SHSTDAPI HRESULT WINAPI
#define SHDOCAPI_(t) t WINAPI
#define SHDOCAPI HRESULT WINAPI
#define WINSHELLAPI
#include <windows.h>
#include <shellapi.h>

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

DWORD_PTR WINAPI SHGetFileInfoW(LPCWSTR path, DWORD attrs, SHFILEINFOW *info, UINT size, UINT flags) {
    (void)attrs;
    if (info != NULL && size >= sizeof(*info)) ZeroMemory(info, sizeof(*info));
    if (path == NULL) return 0;
    if (flags & SHGFI_EXETYPE) return exe_type(path);
    if (info != NULL && size >= sizeof(*info) && (flags & SHGFI_ATTRIBUTES)) {
        DWORD a = GetFileAttributesW(path);
        if (a == INVALID_FILE_ATTRIBUTES) return 0;
        info->dwAttributes = (a & FILE_ATTRIBUTE_DIRECTORY) ? 0x20000000 /* SFGAO_FOLDER */ : 0;
    }
    return 1;
}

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
