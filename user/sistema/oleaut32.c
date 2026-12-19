/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* oleaut32.dll mínima de MONE: cadenas BSTR y VARIANT sencillos, que usan
 * programas de consola como 7-Zip. Se reemplazará por la de Wine cuando
 * MONE tenga COM. */
#define _OLEAUT32_
#include <windows.h>
#include <oleauto.h>

/* Sin biblioteca de C: el compilador puede pedir estas dos. */
void *memcpy(void *d, const void *s, size_t n) {
    void *r = d;
    __asm__ volatile ("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
    return r;
}

void *memset(void *d, int c, size_t n) {
    void *r = d;
    __asm__ volatile ("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory");
    return r;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst; (void)reason; (void)reserved;
    return TRUE;
}

/* Un BSTR guarda delante su largo en bytes (4 bytes) y termina en \0. */
BSTR WINAPI SysAllocStringByteLen(LPCSTR s, UINT bytes) {
    if (bytes >= 0x7fffffe0u) return NULL;
    SIZE_T size = (SIZE_T)bytes + sizeof(DWORD) + sizeof(WCHAR) + 1;
    BYTE *p = HeapAlloc(GetProcessHeap(), 0, (size + 15) & ~(SIZE_T)15);
    if (p == NULL) return NULL;
    *(DWORD *)p = bytes;
    BYTE *data = p + sizeof(DWORD);
    if (s != NULL) CopyMemory(data, s, bytes); else ZeroMemory(data, bytes);
    data[bytes] = data[bytes + 1] = data[bytes + 2] = 0;
    return (BSTR)data;
}

BSTR WINAPI SysAllocStringLen(const OLECHAR *s, UINT len) {
    if (len >= 0x3ffffff0u) return NULL;
    return SysAllocStringByteLen((LPCSTR)s, len * sizeof(WCHAR));
}

BSTR WINAPI SysAllocString(LPCOLESTR s) {
    return s == NULL ? NULL : SysAllocStringLen(s, (UINT)lstrlenW(s));
}

void WINAPI SysFreeString(BSTR s) {
    if (s != NULL) HeapFree(GetProcessHeap(), 0, (BYTE *)s - sizeof(DWORD));
}

UINT WINAPI SysStringByteLen(BSTR s) { return s ? *((DWORD *)s - 1) : 0; }
UINT WINAPI SysStringLen(BSTR s) { return s ? *((DWORD *)s - 1) / sizeof(WCHAR) : 0; }

INT WINAPI SysReAllocStringLen(BSTR *old, const OLECHAR *s, UINT len) {
    if (old == NULL) return FALSE;
    BSTR n = SysAllocStringLen(s, len);
    if (n == NULL) return FALSE;
    SysFreeString(*old);
    *old = n;
    return TRUE;
}

INT WINAPI SysReAllocString(BSTR *old, LPCOLESTR s) {
    return SysReAllocStringLen(old, s, s ? (UINT)lstrlenW(s) : 0);
}

void WINAPI VariantInit(VARIANTARG *v) {
    ZeroMemory(v, sizeof(*v));
    V_VT(v) = VT_EMPTY;
}

HRESULT WINAPI VariantClear(VARIANTARG *v) {
    if (v == NULL) return E_INVALIDARG;
    VARTYPE t = V_VT(v);
    if (t & VT_BYREF) { V_VT(v) = VT_EMPTY; return S_OK; }
    switch (t) {
    case VT_BSTR: SysFreeString(V_BSTR(v)); break;
    case VT_UNKNOWN: case VT_DISPATCH:
        if (V_UNKNOWN(v)) V_UNKNOWN(v)->lpVtbl->Release(V_UNKNOWN(v));
        break;
    default:
        if (t & (VT_ARRAY | VT_VECTOR)) return DISP_E_BADVARTYPE;
        break;
    }
    ZeroMemory(v, sizeof(*v));
    V_VT(v) = VT_EMPTY;
    return S_OK;
}

HRESULT WINAPI VariantCopy(VARIANTARG *dst, VARIANTARG *src) {
    if (dst == NULL || src == NULL) return E_INVALIDARG;
    if (dst == src) return S_OK;
    if (V_VT(src) & (VT_ARRAY | VT_VECTOR)) return DISP_E_BADVARTYPE;
    HRESULT hr = VariantClear(dst);
    if (FAILED(hr)) return hr;
    *dst = *src;
    switch (V_VT(src)) {
    case VT_BSTR:
        if (V_BSTR(src) != NULL) {
            V_BSTR(dst) = SysAllocStringByteLen((LPCSTR)V_BSTR(src), SysStringByteLen(V_BSTR(src)));
            if (V_BSTR(dst) == NULL) { V_VT(dst) = VT_EMPTY; return E_OUTOFMEMORY; }
        }
        break;
    case VT_UNKNOWN: case VT_DISPATCH:
        if (V_UNKNOWN(dst)) V_UNKNOWN(dst)->lpVtbl->AddRef(V_UNKNOWN(dst));
        break;
    }
    return S_OK;
}
