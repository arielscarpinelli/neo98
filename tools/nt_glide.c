// SPDX-License-Identifier: GPL-2.0-or-later
// Glide 2 through GLIDE2X.DLL (tools/nt_glide_driver.cpp): calls that wait in
// its list and calls that answer, the frame buffer, and the pace
// (tools/test_nt_directx.py runs it and looks at the pictures).
#include "nt_gui.h"
int _fltused = 1;
typedef struct { float x, y, z, r, g, b, ooz, a, oow, tmu[6]; } Vertex;
typedef struct { int size; void *points; unsigned stride, mode, origin; } Frame;
#define GLIDE(X) \
    X(void, grGlideInit, (void), 0) X(void, grGlideShutdown, (void), 0) X(void, grSstSelect, (int), 4) \
    X(int, grSstWinOpen, (HANDLE, int, int, int, int, int, int), 28) X(void, grSstWinClose, (void), 0) \
    X(int, grSstScreenWidth, (void), 0) X(void, grBufferClear, (unsigned, unsigned, unsigned), 12) X(void, grBufferSwap, (int), 4) \
    X(void, grColorCombine, (int, int, int, int, int), 20) X(void, grGammaCorrectionValue, (float), 4) \
    X(void, grDrawTriangle, (const Vertex *, const Vertex *, const Vertex *), 12) X(void, grDrawPolygonVertexList, (int, const Vertex *), 8) \
    X(void, grDrawPolygon, (int, const int *, const Vertex *), 12) X(int, grLfbLock, (int, int, int, int, int, Frame *), 24) \
    X(int, grLfbUnlock, (int, int), 8) X(float, guFogTableIndexToW, (int), 4)
#define DECLARE(type, name, arguments, bytes) static type(STD *name) arguments;
GLIDE(DECLARE)
static void Corner(Vertex *v, float x, float y, float r, float g, float b)
{
    const Vertex made = {x, y, 0, r, g, b, 0, 255, 1, {0}};
    *v = made;
}
// Red, green, blue and yellow, each by another function. The vertices are gone
// before the picture is drawn: the list has to have its own.
static void Quarters(void)
{
    static const int order[4] = {3, 2, 1, 0};
    Vertex v[4];
    grBufferClear(0, 0, 0xffff);
    Corner(v, 0, 0, 255, 0, 0), Corner(v + 1, 320, 0, 255, 0, 0), Corner(v + 2, 320, 240, 255, 0, 0), Corner(v + 3, 0, 240, 255, 0, 0);
    grDrawTriangle(v, v + 1, v + 2);
    grDrawTriangle(v, v + 2, v + 3);
    Corner(v, 320, 0, 0, 255, 0), Corner(v + 1, 640, 0, 0, 255, 0), Corner(v + 2, 640, 240, 0, 255, 0), Corner(v + 3, 320, 240, 0, 255, 0);
    grDrawPolygonVertexList(4, v);
    Corner(v, 0, 240, 0, 0, 255), Corner(v + 1, 320, 240, 0, 0, 255), Corner(v + 2, 320, 480, 0, 0, 255), Corner(v + 3, 0, 480, 0, 0, 255);
    grDrawPolygon(4, order, v);
    Corner(v, 320, 240, 255, 255, 0), Corner(v + 1, 640, 240, 255, 255, 0), Corner(v + 2, 640, 480, 255, 255, 0), Corner(v + 3, 320, 480, 255, 255, 0);
    grDrawPolygonVertexList(4, v);
    memset(v, 0, sizeof v);
}
static unsigned Time(int blanks)
{
    unsigned start;
    grBufferSwap(blanks);
    start = GetTickCount();
    for (int i = 0; i < 30; ++i)
        Quarters(), grBufferSwap(blanks);
    return GetTickCount() - start;
}
void Main(void)
{
    WNDCLASSEXW kind = {sizeof kind, 0, DefWindowProcW, 0, 0, 0, 0, 0, (HANDLE)6, 0, L"NeoXP Glide", 0};
    const HANDLE driver = LoadLibraryW(L"glide2x.dll");
    const int wide = GetSystemMetrics(0);
    Frame frame = {sizeof frame};
    HANDLE window;
    MSG message;
    unsigned took;
    if (!Check(driver != 0, L"there is a card"))
        ExitProcess(1);
#define RESOLVE(type, name, arguments, bytes) name = (void *)GetProcAddress(driver, "_" #name "@" #bytes); Check(name != 0, L## #name);
    GLIDE(RESOLVE)
    RegisterClassExW(&kind);
    window = CreateWindowExW(8, kind.name, kind.name, 0x90000000, 0, 0, 640, 480, 0, 0, 0, 0);
    while (PeekMessageW(&message, 0, 0, 0, 1))
        DispatchMessageW(&message);
    ShowCursor(0);
    grGlideInit();
    grSstSelect(0);
    Check(!grSstWinOpen(window, 14, 0, 0, 0, 2, 1), L"1600 by 1200 points are refused");
    Check(grSstWinOpen(window, 7, 0, 0, 0, 2, 1), L"the card gets the screen");
    Check(GetSystemMetrics(0) == 640 && grSstScreenWidth() == 640, L"it has 640 by 480 points");
    Check(guFogTableIndexToW(0) == 1.0f && guFogTableIndexToW(5) > 2.28f && guFogTableIndexToW(5) < 2.29f, L"the fog table has its distances");
    grGammaCorrectionValue(1);
    grColorCombine(1, 0, 0, 2, 0);    // the color of the vertices
    Quarters();
    Check(grLfbLock(0, 1, 0, 0, 0, &frame) && frame.points, L"the picture can be read");
    if (frame.points)
    {
        const unsigned short *points = frame.points;
        const unsigned row = frame.stride / 2;
        Check(points[100 * row + 100] == 0xf800 && points[100 * row + 500] == 0x07e0 && points[400 * row + 100] == 0x001f &&
                  points[400 * row + 500] == 0xffe0, L"it has the four colors");
    }
    Check(grLfbUnlock(0, 1), L"and is given back");
    grBufferSwap(1);
    Say(L"  quarters\n");
    Sleep(1500);
    took = Time(1);
    Check(took > 420 && took < 750, L"30 pictures take half a second");
    took = Time(2);
    Check(took > 900 && took < 1300, L"with two blanks each, a second");
    // More in one blank than the monitor can show: the last one has to stay.
    for (int i = 0; i < 50; ++i)
        grBufferClear(0xffffff, 0, 0xffff), grBufferSwap(0);
    Quarters();
    grBufferSwap(0);
    Say(L"  the last of many\n");
    Sleep(1500);
    grSstWinClose();
    for (int i = 0; i < 3; ++i)
    {
        static const int small[3][3] = {{0, 320, 200}, {3, 512, 384}, {15, 400, 300}};
        const int opened = grSstWinOpen(window, small[i][0], 0, 0, 0, 2, 1);
        unsigned short point = 0;
        grGammaCorrectionValue(1);
        grBufferClear(0xff, 0, 0xffff);
        frame.points = 0;
        if (grLfbLock(0, 1, 0, 0, 0, &frame) && frame.points)
            point = ((const unsigned short *)frame.points)[(small[i][2] - 1) * (frame.stride / 2) + small[i][1] - 1];
        grLfbUnlock(0, 1);
        grBufferSwap(1);
        Check(opened && GetSystemMetrics(0) == small[i][1] && GetSystemMetrics(1) == small[i][2] && point == 0x1f, L"a small mode of the card");
        grSstWinClose();
    }
    Check(GetSystemMetrics(0) == wide, L"the desktop has its size again");
    grGlideShutdown();
    Say(L"GLIDE END\n");
    ExitProcess(0);
}
