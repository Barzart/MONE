/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* ole32.dll mínima de MONE: lo que piden al arrancar programas como el
 * Administrador de archivos de 7-Zip (iniciar COM, arrastrar y soltar,
 * memoria de COM). MONE todavía no tiene objetos COM: CoCreateInstance dice
 * que la clase no existe y el programa sigue sin ella. Se reemplazará por la
 * ole32 de Wine cuando MONE tenga COM completo. */
#define _OLE32_
#include <windows.h>
#include <ole2.h>
#include "minic.h"

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst; (void)reason; (void)reserved;
    return TRUE;
}

static LONG inits;

HRESULT WINAPI CoInitializeEx(LPVOID reserved, DWORD model) {
    (void)reserved; (void)model;
    return InterlockedIncrement(&inits) == 1 ? S_OK : S_FALSE;
}

HRESULT WINAPI CoInitialize(LPVOID reserved) { return CoInitializeEx(reserved, COINIT_APARTMENTTHREADED); }

void WINAPI CoUninitialize(void) {
    if (inits > 0) InterlockedDecrement(&inits);
}

HRESULT WINAPI OleInitialize(LPVOID reserved) { return CoInitialize(reserved); }
void WINAPI OleUninitialize(void) { CoUninitialize(); }

HRESULT WINAPI CoCreateInstance(REFCLSID clsid, LPUNKNOWN outer, DWORD ctx, REFIID iid, LPVOID *out) {
    (void)clsid; (void)outer; (void)ctx; (void)iid;
    if (out == NULL) return E_POINTER;
    *out = NULL;
    return REGDB_E_CLASSNOTREG;
}

LPVOID WINAPI CoTaskMemAlloc(SIZE_T n) { return HeapAlloc(GetProcessHeap(), 0, n ? n : 1); }

LPVOID WINAPI CoTaskMemRealloc(LPVOID p, SIZE_T n) {
    if (p == NULL) return CoTaskMemAlloc(n);
    return HeapReAlloc(GetProcessHeap(), 0, p, n ? n : 1);
}

void WINAPI CoTaskMemFree(LPVOID p) {
    if (p != NULL) HeapFree(GetProcessHeap(), 0, p);
}

/* Arrastrar y soltar entre programas: todavía no. Registrar una ventana
 * "funciona" (no hay quien suelte nada en ella) y arrastrar se cancela. */
HRESULT WINAPI RegisterDragDrop(HWND h, LPDROPTARGET target) {
    (void)target;
    return IsWindow(h) ? S_OK : DRAGDROP_E_INVALIDHWND;
}

HRESULT WINAPI RevokeDragDrop(HWND h) {
    return IsWindow(h) ? S_OK : DRAGDROP_E_INVALIDHWND;
}

HRESULT WINAPI DoDragDrop(LPDATAOBJECT data, LPDROPSOURCE source, DWORD ok, LPDWORD effect) {
    (void)data; (void)source; (void)ok;
    if (effect != NULL) *effect = DROPEFFECT_NONE;
    return DRAGDROP_S_CANCEL;
}

void WINAPI ReleaseStgMedium(STGMEDIUM *m) {
    if (m == NULL) return;
    switch (m->tymed) {
    case TYMED_HGLOBAL:
        if (m->pUnkForRelease == NULL && m->hGlobal != NULL) GlobalFree(m->hGlobal);
        break;
    case TYMED_ISTREAM:
        if (m->pstm != NULL) m->pstm->lpVtbl->Release(m->pstm);
        break;
    case TYMED_ISTORAGE:
        if (m->pstg != NULL) m->pstg->lpVtbl->Release(m->pstg);
        break;
    default:
        break;
    }
    if (m->pUnkForRelease != NULL) m->pUnkForRelease->lpVtbl->Release(m->pUnkForRelease);
    m->tymed = TYMED_NULL;
    m->pUnkForRelease = NULL;
}
