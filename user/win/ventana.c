/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Programa de Windows con ventana, para probar las ventanas de MONE: texto,
 * figuras, una casilla de texto y dos botones. Se compila con MinGW igual
 * que para Windows (gcc -mwindows). */
#include <windows.h>

#define ID_SALUDAR 1
#define ID_CERRAR  2
#define ID_NOMBRE  3
#define ID_RESPUESTA 4

static LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        CreateWindowW(L"Edit", L"", WS_CHILD | WS_VISIBLE, 20, 50, 200, 26, h, (HMENU)ID_NOMBRE, NULL, NULL);
        CreateWindowW(L"Button", L"Saludar", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 230, 50, 100, 26, h,
                      (HMENU)ID_SALUDAR, NULL, NULL);
        CreateWindowW(L"Static", L"Escribe tu nombre y presiona Saludar.", WS_CHILD | WS_VISIBLE, 20, 88, 380, 20, h,
                      (HMENU)ID_RESPUESTA, NULL, NULL);
        CreateWindowW(L"Button", L"Cerrar", WS_CHILD | WS_VISIBLE, 300, 214, 100, 30, h, (HMENU)ID_CERRAR, NULL, NULL);
        SetFocus(GetDlgItem(h, ID_NOMBRE));
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == ID_SALUDAR) {
            WCHAR nombre[64], texto[128];
            GetDlgItemTextW(h, ID_NOMBRE, nombre, 64);
            wsprintfW(texto, L"\u00a1Hola, %s!", nombre[0] ? nombre : L"amigo");
            SetDlgItemTextW(h, ID_RESPUESTA, texto);
            SetWindowTextW(h, texto);
        } else if (LOWORD(wp) == ID_CERRAR) {
            DestroyWindow(h);
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(0x2d, 0x5f, 0xb8));
        TextOutW(dc, 20, 16, L"Un programa de Windows en MONE", 30);
        HBRUSH azul = CreateSolidBrush(RGB(0x6f, 0xa8, 0xff)), naranja = CreateSolidBrush(RGB(0xff, 0xa8, 0x3a));
        HPEN borde = CreatePen(PS_SOLID, 2, RGB(0x1d, 0x23, 0x2b));
        HGDIOBJ viejo_pincel = SelectObject(dc, azul), vieja_pluma = SelectObject(dc, borde);
        Rectangle(dc, 20, 124, 140, 200);
        SelectObject(dc, naranja);
        Ellipse(dc, 160, 124, 280, 200);
        MoveToEx(dc, 20, 206, NULL);
        LineTo(dc, 280, 206);
        SelectObject(dc, viejo_pincel);
        SelectObject(dc, vieja_pluma);
        DeleteObject(azul);
        DeleteObject(naranja);
        DeleteObject(borde);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(7);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show) {
    (void)prev; (void)cmd;
    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"VentanaDePrueba";
    if (!RegisterClassExW(&wc)) return 1;
    RECT r = { 0, 0, 420, 260 };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND h = CreateWindowExW(0, L"VentanaDePrueba", L"Hola desde Windows", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                             CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, NULL, NULL, inst, NULL);
    if (h == NULL) return 2;
    ShowWindow(h, show);
    UpdateWindow(h);
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return (int)m.wParam;
}
