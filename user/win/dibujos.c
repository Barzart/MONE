/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Programa de Windows para probar en MONE las ventanas que cambian de
 * tamaño, los menús, los cuadros de diálogo y las imágenes BMP. Usa
 * recursos (.rc) como los programas de Windows de siempre. */
#include <windows.h>
#include "dibujos.h"

static HBITMAP colores, tablero;
static BOOL listo, cuadricula = TRUE, grande, imagen_bien;

/* Comprueba que las imágenes se cargaron con los colores correctos. */
static BOOL revisar_imagenes(void) {
    if (colores == NULL || tablero == NULL) return FALSE;
    BITMAP bm;
    if (GetObjectW(colores, sizeof(bm), &bm) == 0 || bm.bmWidth != 64 || bm.bmHeight != 48) return FALSE;
    HDC dc = CreateCompatibleDC(NULL);
    HGDIOBJ antes = SelectObject(dc, colores);
    BOOL ok = GetPixel(dc, 5, 5) == RGB(0xe5, 0x39, 0x35) && GetPixel(dc, 20, 40) == RGB(0x43, 0xa0, 0x47)
              && GetPixel(dc, 63, 0) == RGB(0xff, 0x98, 0x00);
    SelectObject(dc, tablero);
    ok = ok && GetPixel(dc, 0, 0) == RGB(0xff, 0xff, 0xff) && GetPixel(dc, 9, 0) == RGB(0x30, 0x30, 0x30)
         && GetPixel(dc, 9, 20) == RGB(0x2d, 0x5f, 0xb8);
    SelectObject(dc, antes);
    DeleteDC(dc);
    return ok;
}

static INT_PTR CALLBACK dialogo(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        SendDlgItemMessageW(h, ID_LISTA, LB_ADDSTRING, 0, (LPARAM)L"Ventanas");
        SendDlgItemMessageW(h, ID_LISTA, LB_ADDSTRING, 0, (LPARAM)L"Men\u00fas");
        SendDlgItemMessageW(h, ID_LISTA, LB_ADDSTRING, 0, (LPARAM)L"Im\u00e1genes");
        SendDlgItemMessageW(h, ID_LISTA, LB_SETCURSEL, 1, 0);
        SendDlgItemMessageW(h, ID_COMBO, CB_ADDSTRING, 0, (LPARAM)L"Espa\u00f1ol");
        SendDlgItemMessageW(h, ID_COMBO, CB_ADDSTRING, 0, (LPARAM)L"English");
        SendDlgItemMessageW(h, ID_COMBO, CB_SETCURSEL, 0, 0);
        CheckDlgButton(h, ID_MOSTRAR, BST_CHECKED);
        return TRUE;
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL) {
            EndDialog(h, LOWORD(wp));
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static void pintar(HWND h, HDC dc) {
    RECT r;
    GetClientRect(h, &r);
    if (cuadricula) {
        HPEN gris = CreatePen(PS_SOLID, 1, RGB(0xe4, 0xe7, 0xec));
        HGDIOBJ antes = SelectObject(dc, gris);
        for (int x = 0; x < r.right; x += 20) { MoveToEx(dc, x, 0, NULL); LineTo(dc, x, r.bottom); }
        for (int y = 0; y < r.bottom; y += 20) { MoveToEx(dc, 0, y, NULL); LineTo(dc, r.right, y); }
        SelectObject(dc, antes);
        DeleteObject(gris);
    }
    HDC mem = CreateCompatibleDC(dc);
    HGDIOBJ antes = SelectObject(mem, colores);
    int escala = grande ? 2 : 1;
    BitBlt(dc, 20, 20, 64, 48, mem, 0, 0, SRCCOPY);
    StretchBlt(dc, 100, 20, 64 * 2 * escala, 48 * escala, mem, 0, 0, 64, 48, SRCCOPY);
    SelectObject(mem, tablero);
    StretchBlt(dc, 20, 90, 64 * escala, 64 * escala, mem, 0, 0, 32, 32, SRCCOPY);
    SelectObject(mem, antes);
    DeleteDC(mem);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(0x2d, 0x5f, 0xb8));
    WCHAR texto[64];
    wsprintfW(texto, L"Tama\u00f1o: %d x %d", (int)r.right, (int)r.bottom);
    TextOutW(dc, 20, r.bottom - 26, texto, lstrlenW(texto));
}

static LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE:
        if (listo) {
            WCHAR t[64];
            wsprintfW(t, L"Dibujos %dx%d", LOWORD(lp), HIWORD(lp));
            SetWindowTextW(h, t);
        }
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_ACERCA: {
            INT_PTR r = DialogBoxParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(ID_DIALOGO), h, dialogo, 0);
            SetWindowTextW(h, r == IDOK ? L"Dialogo: OK" : L"Dialogo: cancelado");
            break;
        }
        case ID_SALIR: DestroyWindow(h); break;
        case ID_CUADRICULA:
            cuadricula = !cuadricula;
            CheckMenuItem(GetMenu(h), ID_CUADRICULA, cuadricula ? MF_CHECKED : MF_UNCHECKED);
            InvalidateRect(h, NULL, TRUE);
            break;
        case ID_NORMAL: case ID_GRANDE:
            grande = LOWORD(wp) == ID_GRANDE;
            CheckMenuRadioItem(GetMenu(h), ID_NORMAL, ID_GRANDE, LOWORD(wp), MF_BYCOMMAND);
            InvalidateRect(h, NULL, TRUE);
            break;
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        pintar(h, dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(imagen_bien ? 5 : 9);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR cmd, int show) {
    (void)prev; (void)cmd;
    colores = LoadBitmapW(inst, MAKEINTRESOURCEW(ID_COLORES));
    tablero = (HBITMAP)LoadImageW(inst, MAKEINTRESOURCEW(ID_TABLERO), IMAGE_BITMAP, 0, 0, 0);
    imagen_bien = revisar_imagenes();
    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszMenuName = MAKEINTRESOURCEW(ID_MENU);
    wc.lpszClassName = L"Dibujos";
    if (!RegisterClassW(&wc)) return 1;
    RECT r = { 0, 0, 400, 260 };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, TRUE);
    HWND h = CreateWindowW(L"Dibujos", imagen_bien ? L"Dibujos de MONE" : L"Dibujos: imagen MAL", WS_OVERLAPPEDWINDOW,
                           CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, NULL, NULL, inst, NULL);
    if (h == NULL) return 2;
    ShowWindow(h, show);
    UpdateWindow(h);
    listo = TRUE;
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return (int)m.wParam;
}
