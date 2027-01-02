// SPDX-License-Identifier: GPL-2.0-or-later
// OpenGL through the original OPENGL32.DLL and NEOGL32.DLL
// (tools/nt_opengl_driver.cpp): in a window with another above it, on the
// whole screen with 16 bits, and with a ramp of the monitor
// (tools/test_nt_directx.py runs it and looks at the pictures).
#include "nt_gui.h"
int _fltused = 1;
static HANDLE window, dc;
static void Pump(void)
{
    MSG message;
    while (PeekMessageW(&message, 0, 0, 0, 1))
        DispatchMessageW(&message);
}
static HANDLE Context(void)
{
    unsigned short format[20] = {40, 1, 0x25, 0, 0x1000, 0, 0, 0, 0, 0, 0, 16};    // double buffer, window, OpenGL; 16 bits, depth 16
    HANDLE made;
    int chosen;
    dc = GetDC(window);
    chosen = ChoosePixelFormat(dc, format);
    Check(chosen >= 1 && chosen <= 4, L"a format of the driver is chosen");
    Check(SetPixelFormat(dc, chosen, format), L"the window gets it");
    made = wglCreateContext(dc);
    Check(made && wglMakeCurrent(dc, made), L"there is a context");
    return made;
}
// Red, green, blue and yellow; the upper two by immediate mode, which waits in
// the list of the thread, the lower two by an array.
static void Quarters(int width, int height)
{
    static const float corners[16] = {-1, -1, 0, -1, 0, 0, -1, 0, 0, -1, 1, -1, 1, 0, 0, 0};
    glViewport(0, 0, width, height);
    glClearColor(0, 0, 0, 0);
    glClear(0x4000);
    glBegin(7);
    glColor3f(1, 0, 0), glVertex2f(-1, 0), glVertex2f(0, 0), glVertex2f(0, 1), glVertex2f(-1, 1);
    glColor3f(0, 1, 0), glVertex2f(0, 0), glVertex2f(1, 0), glVertex2f(1, 1), glVertex2f(0, 1);
    glEnd();
    glEnableClientState(0x8074);
    glVertexPointer(2, 0x1406, 0, corners);
    glColor3f(0, 0, 1), glDrawArrays(7, 0, 4);
    glColor3f(1, 1, 0), glDrawArrays(7, 4, 4);
}
static int Near(unsigned color, unsigned wanted)
{
    for (int i = 0; i < 24; i += 8)
        if ((int)(color >> i & 255) - (int)(wanted >> i & 255) > 8 || (int)(wanted >> i & 255) - (int)(color >> i & 255) > 8)
            return 0;
    return 1;
}
static int Seen(int left, int top, int width, int height)
{
    const HANDLE screen = GetDC(0);
    const unsigned at[4] = {GetPixel(screen, left + width / 4, top + height / 4), GetPixel(screen, left + width * 3 / 4, top + height / 4),
                            GetPixel(screen, left + width / 4, top + height * 3 / 4), GetPixel(screen, left + width * 3 / 4, top + height * 3 / 4)};
    ReleaseDC(0, screen);
    return Near(at[0], 0x0000ff) && Near(at[1], 0x00ff00) && Near(at[2], 0xff0000) && Near(at[3], 0x00ffff);
}
void Main(void)
{
    WNDCLASSEXW kind = {sizeof kind, 0x20, DefWindowProcW, 0, 0, 0, 0, 0, (HANDLE)6, 0, L"NeoXP OpenGL", 0};
    unsigned short mode[110] = {0}, ramp[768];
    unsigned start, pixel[1] = {0};
    const char *name;
    HANDLE made, above, screen;
    RegisterClassExW(&kind);
    window = CreateWindowExW(8, kind.name, kind.name, 0x90000000, 40, 40, 400, 300, 0, 0, 0, 0);
    Pump();
    made = Context();
    name = glGetString(0x1f00);
    if (!Check(name && name[0] == 'N' && name[1] == 'E' && name[2] == 'O', L"the driver is ours"))
        ExitProcess(1);
    Check(wglGetProcAddress("glActiveTextureARB") && !wglGetProcAddress("glNothing"), L"it knows its extensions");
    Quarters(400, 300);
    glReadPixels(300, 225, 1, 1, 0x1908, 0x1401, pixel);
    Check((pixel[0] & 0xffffff) == 0x00ff00 && !glGetError(), L"a point can be read, from the bottom up");
    Check(SwapBuffers(dc) && Seen(40, 40, 400, 300), L"the window shows the picture");
    above = CreateWindowExW(8, kind.name, kind.name, 0x90000000, 120, 100, 50, 50, 0, 0, 0, 0);
    Pump();
    Quarters(400, 300);
    SwapBuffers(dc);
    screen = GetDC(0);
    Check(GetPixel(screen, 145, 125) != 0x0000ff && Near(GetPixel(screen, 100, 100), 0x0000ff), L"and not over the window above it");
    ReleaseDC(0, screen);
    DestroyWindow(above);
    start = GetTickCount();
    for (int i = 0; i < 60; ++i)
        Quarters(400, 300), SwapBuffers(dc);
    start = GetTickCount() - start;
    Check(start > 850 && start < 1400, L"60 pictures take a second");
    wglMakeCurrent(0, 0);
    Check(wglDeleteContext(made), L"the context goes");
    DestroyWindow(window);

    mode[34] = 220;                       // DEVMODEW: its size, which fields, bits, width, height
    *(unsigned *)(mode + 36) = 0x1c0000;
    *(unsigned *)(mode + 84) = 16, *(unsigned *)(mode + 86) = 640, *(unsigned *)(mode + 88) = 480;
    Check(!ChangeDisplaySettingsW(mode, 4), L"the screen gets 640 by 480 points of 16 bits");
    // Larger than the screen, as the demo of Descent 3 has it.
    window = CreateWindowExW(8, kind.name, kind.name, 0x90000000, 0, 0, 800, 600, 0, 0, 0, 0);
    ShowCursor(0);
    Pump();
    made = Context();
    Quarters(640, 480);
    SwapBuffers(dc);
    Quarters(640, 480);
    Check(SwapBuffers(dc) && Seen(0, 0, 640, 480), L"the whole screen shows the picture");
    Say(L"  quarters\n");
    Sleep(1500);
    for (int i = 0; i < 768; ++i)
        ramp[i] = (unsigned short)((i & 255) * 128);
    Check(SetDeviceGammaRamp(dc, ramp), L"the monitor takes a ramp");
    Sleep(1500);
    for (int i = 0; i < 768; ++i)
        ramp[i] = (unsigned short)((i & 255) * 257);
    SetDeviceGammaRamp(dc, ramp);
    wglMakeCurrent(0, 0);
    wglDeleteContext(made);
    ChangeDisplaySettingsW(0, 0);
    Say(L"OPENGL END\n");
    ExitProcess(0);
}
