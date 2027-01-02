// SPDX-License-Identifier: GPL-2.0-or-later
// DirectDraw over the display driver of NeoXP (src/nt/nt_display.cpp): a flip
// chain over the whole screen, the same surface through GDI, and blits
// (tools/test_nt_directx.py looks at the pictures).
#include "nt_gui.h"
typedef struct { unsigned size, flags, height, width; int pitch; unsigned back, mips, alpha, reserved; unsigned char *bits; unsigned keys[8]; unsigned format[8], caps[4], stage; } SURFACE;
static const GUID draw7 = {0x15e65ec0, 0x3b9c, 0x11d2, {0xb9, 0x2f, 0x00, 0x60, 0x97, 0x97, 0xea, 0x5b}};
static int Fill(void *surface, unsigned color)
{
    SURFACE at = {sizeof at};
    if (CALL(surface, 25, (void *, void *, SURFACE *, unsigned, void *), 0, &at, 1, 0))
        return 0;
    for (unsigned y = 0; y < at.height; ++y)
        for (unsigned x = 0; x < at.width; ++x)
            ((unsigned *)(at.bits + y * at.pitch))[x] = x < 16 || y < 16 ? 0xffffff : color;
    return !CALL(surface, 32, (void *, void *), 0);
}
static unsigned Point(void *surface, unsigned x, unsigned y)
{
    SURFACE at = {sizeof at};
    unsigned color = 0x12345678;
    if (!CALL(surface, 25, (void *, void *, SURFACE *, unsigned, void *), 0, &at, 0x11, 0))
    {
        color = ((unsigned *)(at.bits + y * at.pitch))[x] & 0xffffff;
        CALL(surface, 32, (void *, void *), 0);
    }
    return color;
}
void Main(void)
{
    WNDCLASSEXW kind = {sizeof kind, 0, DefWindowProcW, 0, 0, 0, 0, 0, (HANDLE)6, 0, L"NeoXP DirectDraw", 0};
    SURFACE wanted = {sizeof wanted, 0x21};
    unsigned caps[4] = {4}, effects[25] = {sizeof effects}, start, good = 1, driver[95] = {sizeof driver};
    void *draw = 0, *front = 0, *back = 0, *plain = 0;
    HANDLE window, dc = 0;
    RegisterClassExW(&kind);
    window = CreateWindowExW(8, kind.name, kind.name, 0x90000000, 0, 0, 640, 480, 0, 0, 0, 0);
    if (!Check(!DirectDrawCreateEx(0, &draw, &draw7, 0), L"DirectDraw starts"))
        ExitProcess(1);
    Check(!CALL(draw, 11, (void *, void *, void *), driver, 0) && driver[15] >= 64 << 20, L"there is video memory");
    Check(!CALL(draw, 20, (void *, HANDLE, unsigned), window, 0x11), L"the program gets the whole screen");
    Check(!CALL(draw, 21, (void *, unsigned, unsigned, unsigned, unsigned, unsigned), 640, 480, 32, 0, 0), L"it has 640 by 480 points");
    wanted.caps[0] = 0x218, wanted.back = 1;
    if (!Check(!CALL(draw, 6, (void *, void *, void **, void *), &wanted, &front, 0), L"there is a flip chain"))
        ExitProcess(1);
    Check(!CALL(front, 12, (void *, unsigned *, void **), caps, &back), L"with a back buffer");
    Check(Fill(back, 0xff0000) && !CALL(front, 11, (void *, void *, unsigned), 0, 1) && Fill(back, 0x00ff00), L"one is drawn while the other is shown");
    Check(Point(front, 100, 100) == 0xff0000 && Point(back, 100, 100) == 0x00ff00, L"they are two");
    Say(L"  red\n");
    Sleep(1500);
    start = GetTickCount();
    for (int i = 0; i < 61; ++i)
        good &= !CALL(front, 11, (void *, void *, unsigned), 0, 1);
    start = GetTickCount() - start;
    Check(good && start > 900 && start < 1300, L"60 flips take a second");
    start = GetTickCount();
    for (int i = 0; i < 30; ++i)
        good &= !CALL(draw, 22, (void *, unsigned, HANDLE), 1, 0);
    start = GetTickCount() - start;
    Check(good && start > 400 && start < 700, L"30 blanks of the screen take half a second");
    Check(!CALL(front, 17, (void *, HANDLE *), &dc) && SetBkColor(dc, 0xff00ff) != -1 && TextOutW(dc, 40, 40, L"GDI", 3) && !CALL(front, 26, (void *, HANDLE), dc), L"GDI writes on it");
    wanted = (SURFACE){sizeof wanted, 7, 100, 100};
    wanted.caps[0] = 0x4040;
    if (!Check(!CALL(draw, 6, (void *, void *, void **, void *), &wanted, &plain, 0), L"there is a surface in video memory"))
        ExitProcess(1);
    effects[20] = 0x0000ff;
    Check(!CALL(plain, 5, (void *, void *, void *, void *, unsigned, void *), 0, 0, 0, 0x1000400, effects) && Point(plain, 50, 50) == 0xff, L"it is filled");
    Check(!CALL(front, 7, (void *, unsigned, unsigned, void *, void *, unsigned), 200, 200, plain, 0, 0x10) && Point(front, 250, 250) == 0xff, L"and copied to the screen");
    Say(L"  blue\n");
    Sleep(1500);
    RELEASE(plain);
    RELEASE(front);
    CALL(draw, 19, (void *));
    CALL(draw, 20, (void *, HANDLE, unsigned), window, 8);
    Check(!CALL(draw, 2, (void *)), L"DirectDraw ends");
    Say(L"DIRECTDRAW END\n");
    ExitProcess(0);
}
