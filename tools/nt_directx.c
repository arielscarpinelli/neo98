// SPDX-License-Identifier: GPL-2.0-or-later
// DirectSound, DirectInput and DirectShow through the original DLLs of an
// installed Windows (tools/test_nt_directx.py). The test hears the tone, types
// and moves the mouse, and looks at the film.
#include "nt_gui.h"
typedef struct { unsigned a; unsigned short b, c; unsigned char d[8]; } GUID;
// Method n of an object, by its place in the table.
#define CALL(object, n, types, ...) ((int(STD *) types)(*(void ***)(object))[n])(object, ##__VA_ARGS__)
#define RELEASE(object) CALL(object, 2, (void *))
static HANDLE window;
static int STD Procedure(HANDLE target, unsigned message, unsigned wide, unsigned l) { return DefWindowProcW(target, message, wide, l); }
static void Pump(unsigned ms)
{
    MSG message;
    for (unsigned start = GetTickCount(); GetTickCount() - start < ms; Sleep(5))
        while (PeekMessageW(&message, 0, 0, 0, 1))
            DispatchMessageW(&message);
}
// ------------------------------------------------------------ DirectSound
static void Sound(void)
{
    const struct { unsigned short tag, channels; unsigned rate, bytes; unsigned short align, bits, more; } format = {1, 1, 22050, 44100, 2, 16, 0};
    struct { unsigned size, flags, bytes, reserved; const void *format; GUID algorithm; } wanted = {36, 0x100e0, 22050, 0, &format, {0}};
    void *sound = 0, *buffer = 0;
    short *first = 0, *second = 0;
    unsigned bytes = 0, more = 0, play = 0, later = 0, status = 0;
    if (!Check(!DirectSoundCreate8(0, &sound, 0), L"DirectSound starts"))
        return;
    Check(!CALL(sound, 6, (void *, HANDLE, unsigned), window, 2), L"the window gets its share of it");
    if (!Check(!CALL(sound, 3, (void *, void *, void **, void *), &wanted, &buffer, 0), L"it makes a buffer of half a second"))
        return;
    Check(!CALL(buffer, 11, (void *, unsigned, unsigned, void *, unsigned *, void *, unsigned *, unsigned), 0, 0, &first, &bytes, &second, &more, 2) &&
              first && bytes == 22050, L"the buffer can be written");
    for (unsigned i = 0; first && i < bytes / 2; ++i)
        first[i] = i % 50 < 25 ? 8000 : -8000;
    CALL(buffer, 19, (void *, void *, unsigned, void *, unsigned), first, bytes, second, more);
    Check(!CALL(buffer, 12, (void *, unsigned, unsigned, unsigned), 0, 0, 1), L"it plays round and round");
    Pump(300);
    CALL(buffer, 4, (void *, unsigned *, unsigned *), &play, 0);
    Pump(200);
    CALL(buffer, 4, (void *, unsigned *, unsigned *), &later, 0);
    Check(!CALL(buffer, 9, (void *, unsigned *), &status) && status == 5 && play != later, L"the place it plays at moves");
    Pump(500);
    Check(!CALL(buffer, 18, (void *)) && !CALL(buffer, 9, (void *, unsigned *), &status) && !status, L"it stops");
    RELEASE(buffer);
    RELEASE(sound);
}
// ------------------------------------------------------------ DirectInput
static const GUID input8 = {0xbf798031, 0x483a, 0x4da2, {0xaa, 0x99, 0x5d, 0x64, 0xed, 0x36, 0x97, 0x00}};
#define INPUT_GUID(a) {a, 0xd5a0, 0x11cf, {0xbf, 0xc7, 0x44, 0x45, 0x53, 0x54, 0, 0}}
#define AXIS_GUID(a) {a, 0xc9f3, 0x11cf, {0xbf, 0xc7, 0x44, 0x45, 0x53, 0x54, 0, 0}}
static const GUID keyboard_id = INPUT_GUID(0x6f1d2b61), mouse_id = INPUT_GUID(0x6f1d2b60);
static const GUID axes[3] = {AXIS_GUID(0xa36d02e0), AXIS_GUID(0xa36d02e1), AXIS_GUID(0xa36d02e2)};
static const GUID key = {0x55728220, 0xd33c, 0x11cf, {0xbf, 0xc7, 0x44, 0x45, 0x53, 0x54, 0, 0}};
typedef struct { const GUID *id; unsigned offset, type, flags; } FIELD;
typedef struct { unsigned size, field, flags, bytes, count; FIELD *fields; } FORMAT;
static FIELD keys[256], parts[7];
static void *Device(void *input, const GUID *id, const FORMAT *format)
{
    const unsigned buffer[5] = {20, 16, 0, 0, 64};    // DIPROP_BUFFERSIZE
    void *device = 0;
    if (CALL(input, 3, (void *, const GUID *, void **, void *), id, &device, 0) || CALL(device, 11, (void *, const FORMAT *), format) ||
        CALL(device, 13, (void *, HANDLE, unsigned), window, 10) || CALL(device, 6, (void *, unsigned, const void *), 1, buffer) || CALL(device, 7, (void *)))
        return 0;
    return device;
}
static void Input(void)
{
    const FORMAT of_keys = {24, 16, 2, 256, 256, keys}, of_mouse = {24, 16, 2, 16, 7, parts};
    struct { unsigned offset, data, time, number, user; } happened[16];
    unsigned count;
    void *input = 0, *keyboard, *mouse;
    int x = 0, y = 0, button = 0, letter = 0, let_go = 0;
    for (unsigned i = 0; i < 256; ++i)
        keys[i] = (FIELD){&key, i, 0x8000000c | i << 8, 0};
    for (unsigned i = 0; i < 7; ++i)
        parts[i] = (FIELD){i < 3 ? &axes[i] : 0, i < 3 ? i * 4 : i + 9, i < 2 ? 0x00ffff03 : i == 2 ? 0x80ffff03 : 0x80ffff0c, 0};
    if (!Check(!DirectInput8Create(GetModuleHandleW(0), 0x800, &input8, &input, 0), L"DirectInput starts"))
        return;
    keyboard = Device(input, &keyboard_id, &of_keys);
    Check(keyboard != 0, L"the keyboard is there");
    mouse = Device(input, &mouse_id, &of_mouse);
    Check(mouse != 0, L"the mouse is there");
    if (!keyboard || !mouse)
        return;
    Say(L"  now A, and the mouse\n");
    for (unsigned start = GetTickCount(); GetTickCount() - start < 15000 && !(let_go && x && y && button); Pump(5))
    {
        // What is pressed for a moment only is found in the buffer, not in the state.
        count = 16;
        if (CALL(keyboard, 10, (void *, unsigned, void *, unsigned *, unsigned), 20, happened, &count, 0) >= 0)
            for (unsigned i = 0; i < count; ++i)
                if (happened[i].offset == 0x1e)
                    letter |= happened[i].data & 0x80, let_go |= letter && !(happened[i].data & 0x80);
        count = 16;
        if (CALL(mouse, 10, (void *, unsigned, void *, unsigned *, unsigned), 20, happened, &count, 0) >= 0)
            for (unsigned i = 0; i < count; ++i)
            {
                int *what = happened[i].offset >= 12 ? &button : happened[i].offset ? &y : &x;
                *what |= happened[i].offset >= 12 ? (int)happened[i].data & 0x80 : (int)happened[i].data;
            }
    }
    Check(letter && let_go, L"A is pressed and let go");
    Check(x && y, L"the mouse moves");
    Check(button, L"its button is pressed");
    RELEASE(keyboard);
    RELEASE(mouse);
    RELEASE(input);
}
// ------------------------------------------------------------- DirectShow
#define QUARTZ_GUID(a) {a, 0x0ad4, 0x11ce, {0xb0, 0x3a, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70}}
static const GUID filter_graph = {0xe436ebb3, 0x524f, 0x11ce, {0x9f, 0x53, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70}};
static const GUID builder_id = QUARTZ_GUID(0x56a868a9), control_id = QUARTZ_GUID(0x56a868b1), event_id = QUARTZ_GUID(0x56a868b6), video_id = QUARTZ_GUID(0x56a868b5), position_id = QUARTZ_GUID(0x56a868b2);
static void Show(const WCHAR *file, int film, int whole, const WCHAR *what)
{
    void *graph = 0, *control = 0, *event = 0, *video = 0, *position = 0;
    union { double value; int half[2]; } at = {0};
    int width = 0, height = 0, code = 0, state = 0;
    Say(what);
    Say(L":\n");
    if (!Check(!CoCreateInstance(&filter_graph, 0, 1, &builder_id, &graph), L"DirectShow makes a graph"))
        return;
    const int error = CALL(graph, 13, (void *, const WCHAR *, const WCHAR *), file, 0);
    SetLastError((unsigned)error & 0xffff);
    if (!Check(error >= 0, L"it finds filters for the file"))
        return;
    CALL(graph, 0, (void *, const GUID *, void **), &control_id, &control);
    CALL(graph, 0, (void *, const GUID *, void **), &event_id, &event);
    CALL(graph, 0, (void *, const GUID *, void **), &video_id, &video);
    CALL(graph, 0, (void *, const GUID *, void **), &position_id, &position);
    if (film)
        Check(video && !CALL(video, 10, (void *, int *), &width) && !CALL(video, 11, (void *, int *), &height) && width > 0 && height > 0, L"the film has a size");
    Check(CALL(control, 7, (void *)) >= 0 && CALL(control, 10, (void *, int, int *), 3000, &state) >= 0 && state == 2, L"it runs");
    for (unsigned start = GetTickCount(); GetTickCount() - start < (whole ? 20000u : 3000u) && !code; Pump(20))
        CALL(event, 9, (void *, int, int *), 0, &code);
    if (whole)
        Check(code == 1, L"it plays to the end");
    else
        Check(!code && !CALL(position, 9, (void *, double *), &at.value) && at.half[1] >= 0x40000000, L"it is two seconds further on");
    CALL(control, 9, (void *));
    RELEASE(position);
    RELEASE(video);
    RELEASE(event);
    RELEASE(control);
    RELEASE(graph);
}
void Main(void)
{
    WNDCLASSEXW kind = {sizeof kind, 0, Procedure, 0, 0, 0, 0, 0, (HANDLE)6, 0, L"NeoXP DirectX", 0};
    RegisterClassExW(&kind);
    window = CreateWindowExW(0, kind.name, kind.name, 0x10cf0000, 20, 20, 300, 200, 0, 0, 0, 0);
    Pump(200);
    Sound();
    Input();
    CoInitialize(0);
    Show(L"C:\\WINDOWS\\Media\\Windows XP Ding.wav", 0, 1, L"a sound");
    Show(L"C:\\WINDOWS\\clock.avi", 1, 1, L"a film");
    Show(L"C:\\WINDOWS\\system32\\oobe\\images\\title.wma", 0, 0, L"music of Windows Media");
    Say(L"DIRECTX END\n");
    ExitProcess(0);
}
