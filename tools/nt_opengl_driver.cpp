// SPDX-License-Identifier: GPL-2.0-or-later
// NEOGL32.DLL: the installable client driver of NeoXP for the original
// OPENGL32.DLL, which finds it by the registry (src/nt/nt_registry.cpp). It
// draws nothing: calls that need no answer wait in a list of the thread, and
// the next one that does takes them along to \\.\NeoOpenGL (src/nt/nt_opengl.cpp).
// The picture of a window goes out through GDI, which knows what covers it.
extern "C"
{
#include "nt_gui.h"
}
#include "../src/nt/nt_opengl.h"
using namespace NeoOpenGL;
using Win98OpenGL::DispatchCount;
#define EXPORT extern "C" int STD
#pragma comment(linker, "/export:DrvCreateContext=_DrvCreateContext@4")
#pragma comment(linker, "/export:DrvCreateLayerContext=_DrvCreateLayerContext@8")
#pragma comment(linker, "/export:DrvDeleteContext=_DrvDeleteContext@4")
#pragma comment(linker, "/export:DrvSetContext=_DrvSetContext@12")
#pragma comment(linker, "/export:DrvReleaseContext=_DrvReleaseContext@4")
#pragma comment(linker, "/export:DrvCopyContext=_DrvCopyContext@12")
#pragma comment(linker, "/export:DrvShareLists=_DrvShareLists@8")
#pragma comment(linker, "/export:DrvGetProcAddress=_DrvGetProcAddress@4")
#pragma comment(linker, "/export:DrvDescribeLayerPlane=_DrvDescribeLayerPlane@20")
#pragma comment(linker, "/export:DrvSetLayerPaletteEntries=_DrvSetLayerPaletteEntries@20")
#pragma comment(linker, "/export:DrvGetLayerPaletteEntries=_DrvGetLayerPaletteEntries@20")
#pragma comment(linker, "/export:DrvRealizeLayerPalette=_DrvRealizeLayerPalette@12")
#pragma comment(linker, "/export:DrvSwapLayerBuffers=_DrvSwapLayerBuffers@8")
#pragma comment(linker, "/export:DrvDescribePixelFormat=_DrvDescribePixelFormat@16")
#pragma comment(linker, "/export:DrvSetPixelFormat=_DrvSetPixelFormat@8")
#pragma comment(linker, "/export:DrvSwapBuffers=_DrvSwapBuffers@4")
#pragma comment(linker, "/export:DrvValidateVersion=_DrvValidateVersion@4")
#pragma comment(linker, "/export:DrvSetCallbackProcs=_DrvSetCallbackProcs@8")

struct Window    // one that has a pixel format, and what its pictures go through
{
    HANDLE handle, memory, bitmap, before;
    unsigned format;
    void *points;
    int width, height;
};
struct List { unsigned context, count; OpenGLBatch::Command commands[Capacity]; };
static HANDLE device = HANDLE(-1);
static unsigned slot = ~0u, lock[6], table[1 + DispatchCount];
static char texts[Strings * StringBytes];
static Window windows[64];
static HANDLE context_windows[1024];

static bool Ask(Request request, const void *in, unsigned bytes, void *out = nullptr, unsigned room = 0)
{
    unsigned returned;
    return DeviceIoControl(device, Code(request), in, bytes, out, room, &returned, nullptr);
}
static List *Mine() { return static_cast<List *>(TlsGetValue(slot)); }

// ------------------------------------------------------------------ windows
static Window *Known(HANDLE handle)
{
    for (auto &window : windows)
        if (handle && window.handle == handle)
            return &window;
    return nullptr;
}
static void Empty(Window &window)
{
    if (window.memory)
    {
        SelectObject(window.memory, window.before);
        DeleteObject(window.bitmap);
        DeleteDC(window.memory);
    }
    window.memory = nullptr;
    window.points = nullptr;
}
static Window *Remember(HANDLE handle)
{
    if (Window *known = Known(handle))
        return known;
    for (auto &window : windows)
        if (!window.handle || !IsWindow(window.handle))
        {
            Empty(window);
            window.handle = handle;
            return &window;
        }
    return nullptr;
}
// The buffers are as large as the window, or as the screen where it covers that
// and goes on past its edges: the demo of Descent 3 makes a window of the size
// of the desktop and then sets a smaller mode.
static void Size(HANDLE handle, int &width, int &height, bool &covers)
{
    RECT area = {};
    long corner[2] = {};
    const int across = GetSystemMetrics(0), down = GetSystemMetrics(1);
    GetClientRect(handle, &area);
    ClientToScreen(handle, corner);
    width = area.right > 0 ? area.right : 1;
    height = area.bottom > 0 ? area.bottom : 1;
    covers = !corner[0] && !corner[1] && width >= across && height >= down;
    if (covers)
        width = across, height = down;
}
static void Present(HANDLE dc, unsigned context, bool swap)
{
    const HANDLE handle = WindowFromDC(dc);
    Window *window = Known(handle);
    if (!window)
        return;
    int width, height;
    bool covers;
    Size(handle, width, height, covers);
    // Nothing above it and no pointer: the picture goes to the screen itself.
    RECT clip = {};
    struct { unsigned size, flags; HANDLE cursor; long x, y; } pointer = {20, 0, nullptr, 0, 0};
    const bool whole = covers && IsWindowVisible(handle) && GetClipBox(dc, &clip) == 2 && !clip.left && !clip.top && clip.right >= width &&
                       clip.bottom >= height && GetCursorInfo(&pointer) && !(pointer.flags & 1 && pointer.cursor);
    if (!whole && (!window->memory || window->width != width || window->height != height))
    {
        Empty(*window);
        const unsigned information[11] = {40, unsigned(width), unsigned(-height), 1 | 32 << 16};    // rows from the top
        window->memory = CreateCompatibleDC(dc);
        window->bitmap = CreateDIBSection(dc, information, 0, &window->points, nullptr, 0);
        if (!window->memory || !window->bitmap)
        {
            DeleteDC(window->memory);
            window->memory = nullptr;
            return;
        }
        window->before = SelectObject(window->memory, window->bitmap);
        window->width = width, window->height = height;
    }
    GdiFlush();
    const ShowBlock block = {context, swap, unsigned(width), unsigned(height), whole ? 0 : unsigned(window->points), unsigned(width), unsigned(height)};
    unsigned shown[2] = {};
    if (Ask(NeoOpenGL::Show, &block, sizeof block, shown, sizeof shown) && shown[0] && !whole)
        BitBlt(dc, 0, 0, int(shown[0]) < width ? shown[0] : width, int(shown[1]) < height ? shown[1] : height, window->memory, 0, 0, 0xcc0020);
}

// -------------------------------------------------------------------- calls
static unsigned Send(List &list, unsigned entry, const unsigned *arguments)
{
    const CallBlock block = {list.context, unsigned(list.commands), list.count, entry, unsigned(arguments)};
    unsigned answer[2] = {};
    list.count = 0;
    Ask(Call, &block, sizeof block, answer, sizeof answer);
    if (answer[1])
    {
        const HANDLE window = context_windows[list.context], dc = GetDC(window);
        Present(dc, list.context, false);
        ReleaseDC(window, dc);
    }
    return answer[0];
}
// Every function of OpenGL comes here with its number and its arguments.
extern "C" unsigned STD Enter(unsigned entry, const unsigned *arguments)
{
    List *list = Mine();
    if (!list || !list->context)
        return 0;
    if (!OpenGLBatch::Eligible(entry))
        return Send(*list, entry, arguments);
    const unsigned value = OpenGLBatch::ByValue(entry);
    const bool pointer = value != ~0u || OpenGLBatch::FourBytes(entry);
    auto &command = list->commands[list->count];
    command.slot = value != ~0u ? value : entry;
    const unsigned words = pointer && value == ~0u ? 1 : OpenGL::ArgumentBytes(command.slot) / 4;
    const unsigned *from = pointer ? reinterpret_cast<const unsigned *>(arguments[0]) : arguments;
    for (unsigned i = 0; i < words; ++i)
        command.args[i] = from[i];
    if (++list->count == Capacity)
        Send(*list, ~0u, nullptr);
    return 0;
}
template <unsigned Number> __declspec(naked) void Function()
{
    asm volatile("leal 4(%%esp), %%eax\n\tpushl %%eax\n\tpushl %0\n\tcalll _Enter@8\n\tretl %1" ::"i"(Number), "i"(OpenGL::ArgumentBytes(Number)));
}
template <typename Number, Number... Value> struct Sequence {};
template <unsigned... Number> static void Fill(Sequence<unsigned, Number...>)
{
    void (*const functions[])() = {&Function<Number>...};
    for (unsigned i = 0; i < sizeof...(Number); ++i)
        table[1 + i] = unsigned(functions[i]);
}
template <unsigned... Index> static unsigned Extension(Sequence<unsigned, Index...>, const char *name)
{
    static void (*const functions[])() = {&Function<OpenGL::Extensions[Index].entry>...};
    for (unsigned i = 0; i < sizeof...(Index); ++i)
    {
        const char *a = OpenGL::Extensions[i].name, *b = name;
        while (*a && *a == *b)
            ++a, ++b;
        if (*a == *b)
            return unsigned(functions[i]);
    }
    return 0;
}

// --------------------------------------------------- what OPENGL32.DLL calls
EXPORT DrvValidateVersion(unsigned version) { return version == DriverVersion; }
EXPORT DrvSetCallbackProcs(unsigned, void *) { return 0; }
EXPORT DrvDescribePixelFormat(HANDLE, unsigned format, unsigned bytes, void *out)
{
    unsigned char made[PixelFormatBytes];
    if (out && format >= 1 && format <= Formats && Ask(Describe, &format, 4, made, sizeof made))
        memcpy(out, made, bytes < sizeof made ? bytes : sizeof made);
    return Formats;
}
EXPORT DrvSetPixelFormat(HANDLE dc, unsigned format)
{
    if (format < 1 || format > Formats)
        return 0;
    EnterCriticalSection(lock);
    Window *window = Remember(WindowFromDC(dc));
    if (window)
        window->format = format;
    LeaveCriticalSection(lock);
    return window != nullptr;
}
EXPORT DrvCreateContext(HANDLE dc)
{
    const Window *window = Known(WindowFromDC(dc));
    unsigned made = 0;
    if (!window)
        return 0;
    const unsigned in[2] = {window->format, unsigned(window->handle)};
    if (!Ask(Create, in, sizeof in, &made, sizeof made) || made >= sizeof context_windows / sizeof *context_windows)
        return 0;
    context_windows[made] = window->handle;
    return int(made);
}
EXPORT DrvCreateLayerContext(HANDLE dc, int layer) { return layer ? 0 : DrvCreateContext(dc); }
EXPORT DrvDeleteContext(unsigned context)
{
    List *list = Mine();
    if (list && list->context == context)
        list->context = list->count = 0;
    return Ask(Delete, &context, 4);
}
EXPORT DrvSetContext(HANDLE dc, unsigned context, void *)
{
    List *list = Mine();
    if (!list)
    {
        list = static_cast<List *>(HeapAlloc(GetProcessHeap(), 8, sizeof *list));
        if (!list)
            return 0;
        TlsSetValue(slot, list);
    }
    if (list->context && list->count)
        Send(*list, ~0u, nullptr);
    const HANDLE window = WindowFromDC(dc);
    int width, height;
    bool covers;
    Size(window, width, height, covers);
    const unsigned in[4] = {context, unsigned(window), unsigned(width), unsigned(height)};
    if (!Ask(Current, in, sizeof in))
        return 0;
    context_windows[context] = window;
    list->context = context;
    return int(table);
}
EXPORT DrvReleaseContext(unsigned context)
{
    List *list = Mine();
    if (list && list->context == context)
    {
        Send(*list, Win98OpenGL::Slot::Flush, nullptr);    // what was drawn goes out first
        list->context = 0;
    }
    return 1;
}
EXPORT DrvSwapBuffers(HANDLE dc)
{
    // The context of this thread if it draws into this window, else any.
    const HANDLE window = WindowFromDC(dc);
    List *list = Mine();
    unsigned context = 0;
    if (list && list->context)
    {
        if (list->count)
            Send(*list, ~0u, nullptr);
        if (context_windows[list->context] == window)
            context = list->context;
    }
    for (unsigned i = 1; !context && window && i < sizeof context_windows / sizeof *context_windows; ++i)
        if (context_windows[i] == window)
            context = i;
    if (!context)
        return 0;
    Present(dc, context, true);
    return 1;
}
EXPORT DrvShareLists(unsigned first, unsigned second)
{
    const unsigned in[2] = {first, second};
    return Ask(Share, in, sizeof in);
}
EXPORT DrvGetProcAddress(const char *name)
{
    return int(Extension(__make_integer_seq<Sequence, unsigned, sizeof OpenGL::Extensions / sizeof *OpenGL::Extensions>{}, name));
}
EXPORT DrvCopyContext(unsigned, unsigned, unsigned) { return 0; }
EXPORT DrvDescribeLayerPlane(HANDLE, int, int, unsigned, void *) { return 0; }
EXPORT DrvSetLayerPaletteEntries(HANDLE, int, int, int, const void *) { return 0; }
EXPORT DrvGetLayerPaletteEntries(HANDLE, int, int, int, void *) { return 0; }
EXPORT DrvRealizeLayerPalette(HANDLE, int, int) { return 0; }
EXPORT DrvSwapLayerBuffers(HANDLE dc, unsigned planes) { return planes & 1 ? DrvSwapBuffers(dc) : 0; }

EXPORT Main(HANDLE, unsigned reason, void *)
{
    if (reason == 1)
    {
        const unsigned at = unsigned(texts);
        device = CreateFileW(L"\\\\.\\NeoOpenGL", 0xc0000000u, 3, nullptr, 3, 0, nullptr);
        slot = TlsAlloc();
        InitializeCriticalSection(lock);
        table[0] = DispatchCount;
        Fill(__make_integer_seq<Sequence, unsigned, DispatchCount>{});
        return device != HANDLE(-1) && slot != ~0u && Ask(Texts, &at, 4);
    }
    if (reason == 3)
        HeapFree(GetProcessHeap(), 0, Mine());
    return 1;
}
