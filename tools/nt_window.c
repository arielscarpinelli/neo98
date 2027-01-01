// SPDX-License-Identifier: GPL-2.0-or-later
// A window with text: the first program of phase 3.
#include "nt_gui.h"
static int STD Procedure(HANDLE window, unsigned message, unsigned wide, unsigned l)
{
    PAINTSTRUCT paint;
    RECT area;
    switch (message)
    {
    case 0x0f:    // WM_PAINT
        BeginPaint(window, &paint);
        SelectObject(paint.dc, CreateFontW(36, 0, 0, 0, 700, 0, 0, 0, 0, 0, 0, 0, 0, L"Arial"));
        TextOutW(paint.dc, 20, 20, L"Hello, NeoXP", 12);
        SelectObject(paint.dc, CreateFontW(16, 0, 0, 0, 400, 0, 0, 0, 0, 0, 0, 0, 0, L"Tahoma"));
        GetClientRect(window, &area);
        area.top = 80;
        area.left = 20;
        DrawTextW(paint.dc, L"Original USER32, GDI32 and WIN32K.SYS of Windows XP\non a kernel of its own.", -1, &area, 0);
        EndPaint(window, &paint);
        return 0;
    case 0x113:    // WM_TIMER: the test has its picture
    case 2:        // WM_DESTROY
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wide, l);
}
void Main(void)
{
    WNDCLASSEXW kind = {sizeof kind, 3, Procedure, 0, 0, GetModuleHandleW(0), 0, 0, (HANDLE)6, 0, L"NeoXP", 0};
    HANDLE window;
    MSG message;
    kind.cursor = LoadCursorW(0, (const WCHAR *)32512);
    kind.icon = LoadIconW(0, (const WCHAR *)32512);
    Check(RegisterClassExW(&kind) != 0, L"RegisterClassEx");
    window = CreateWindowExW(0, L"NeoXP", L"NeoXP", 0x00cf0000, 100, 100, 440, 240, 0, 0, kind.instance, 0);
    Check(window != 0, L"CreateWindowEx");
    ShowWindow(window, 1);
    Check(UpdateWindow(window), L"UpdateWindow");
    SetTimer(window, 1, 300, 0);
    while (GetMessageW(&message, 0, 0, 0) > 0)
    {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    Say(L"  ok   the message loop ends\n");
    ExitProcess(0);
}
