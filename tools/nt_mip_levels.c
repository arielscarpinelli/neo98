// SPDX-License-Identifier: GPL-2.0-or-later
// The levels below 4x4 of block compressed textures in Direct3D 9. The runtime
// of Windows XP copies them out of surfaces of a whole block, 2x2 and 1x1 of a
// 4x4 one; they used to be refused, and the ropes of the airship of 3DMark05
// were purple from afar (tools/test_nt_directx.py runs this).
#include "nt_gui.h"
int _fltused;   // what the compiler asks for where there are floats
#define OK(object, slot, types, ...) (good &= CALL(object, slot, types, __VA_ARGS__) >= 0)
typedef struct { int pitch; unsigned char *bits; } LOCKED;
typedef struct { unsigned width, height, format, count, samples, quality, effect; HANDLE window; unsigned windowed, depth, depth_format, flags, rate, interval; } PRESENT;
static const unsigned short colors[10] = {0xf800, 0x07e0, 0x001f, 0xffe0, 0x07ff, 0xf81f, 0x8000, 0x0400, 0x0010, 0xffff};
static int Near(unsigned seen, unsigned short color)
{
    const int want[3] = {(color >> 11) * 255 / 31, (color >> 5 & 63) * 255 / 63, (color & 31) * 255 / 31};
    for (int i = 0; i < 3; ++i)
    {
        const int apart = (int)(seen >> (16 - 8 * i) & 255) - want[i];
        if (apart > 9 || apart < -9)
            return 0;
    }
    return 1;
}
void Main(void)
{
    static const WCHAR *const names[4] = {L"every level of a managed DXT1 texture has its color", L"and of a DXT3 one",
                                          L"and of a DXT1 texture that UpdateTexture fills", L"and of a DXT3 one"};
    HANDLE window = CreateWindowExW(8, L"STATIC", L"levels", 0x90000000, 0, 0, 64, 64, 0, 0, 0, 0);
    void *(__stdcall *create)(unsigned) = (void *)GetProcAddress(LoadLibraryW(L"D3D9.DLL"), "Direct3DCreate9");
    PRESENT present = {64, 64, 0, 0, 0, 0, 1, window, 1};
    void *direct = create ? create(32) : 0, *device = 0, *target = 0, *copy = 0;
    LOCKED at;
    int good = 1;
    if (!Check(direct && CALL(direct, 16, (void *, unsigned, unsigned, HANDLE, unsigned, PRESENT *, void **), 0, 1, window, 0x40, &present, &device) >= 0,
               L"Direct3D 9 has a device"))
        ExitProcess(1);
    OK(device, 28, (void *, unsigned, unsigned, unsigned, unsigned, unsigned, int, void **, void *), 64, 64, 21, 0, 0, 0, &target, 0);
    OK(device, 36, (void *, unsigned, unsigned, unsigned, unsigned, void **, void *), 64, 64, 21, 2, &copy, 0);
    OK(device, 37, (void *, unsigned, void *), 0, target);
    OK(device, 89, (void *, unsigned), 0x104);                          // XYZRHW, one set of coordinates
    OK(device, 57, (void *, unsigned, unsigned), 7, 0);                 // no Z buffer
    OK(device, 67, (void *, unsigned, unsigned, unsigned), 0, 1, 2);    // the color of the texture
    OK(device, 67, (void *, unsigned, unsigned, unsigned), 0, 2, 2);
    OK(device, 69, (void *, unsigned, unsigned, unsigned), 0, 7, 1);    // the nearest level
    Check(good, L"it is ready to draw");
    for (unsigned turn = 0; turn < 4; ++turn)
    {
        const unsigned block = turn & 1 ? 16 : 8, format = turn & 1 ? 0x33545844 : 0x31545844, update = turn >> 1;
        void *filled = 0, *drawn;
        unsigned right = 0;
        good = 1;
        OK(device, 23, (void *, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, void **, void *), 32, 512, 0, 0, format, update ? 2 : 1, &filled, 0);
        for (unsigned level = 0; good && level < 10; ++level)
        {
            const unsigned width = 32 >> level ? 32 >> level : 1, height = 512 >> level;
            OK(filled, 19, (void *, unsigned, LOCKED *, void *, unsigned), level, &at, 0, 0);
            for (unsigned y = 0; good && y < (height + 3) / 4; ++y)
                for (unsigned x = 0; x < (width + 3) / 4; ++x)
                {
                    unsigned *to = (unsigned *)(at.bits + y * at.pitch + x * block);
                    if (block == 16)
                        *to++ = 0xffffffff, *to++ = 0xffffffff;
                    *to++ = colors[level] | (unsigned)colors[level] << 16, *to = 0;
                }
            OK(filled, 20, (void *, unsigned), level);
        }
        drawn = filled;
        if (update)
        {
            OK(device, 23, (void *, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, void **, void *), 32, 512, 0, 0, format, 0, &drawn, 0);
            OK(device, 31, (void *, void *, void *), filled, drawn);
        }
        OK(device, 65, (void *, unsigned, void *), 0, drawn);
        for (unsigned level = 0; good && level < 10; ++level)
        {
            // As many texels to a pixel as the level is smaller than the texture.
            const float u = 2.0f * (1 << level), v = u / 16;
            const float square[4][6] = {{0, 0, .5f, 1, 0, 0}, {64, 0, .5f, 1, u, 0}, {0, 64, .5f, 1, 0, v}, {64, 64, .5f, 1, u, v}};
            OK(device, 43, (void *, unsigned, void *, unsigned, unsigned, float, unsigned), 0, 0, 1, 0xff123456, 0, 0);
            OK(device, 41, (void *));
            OK(device, 83, (void *, unsigned, unsigned, const void *, unsigned), 5, 2, square, sizeof square[0]);
            OK(device, 42, (void *));
            OK(device, 32, (void *, void *, void *), target, copy);
            OK(copy, 13, (void *, LOCKED *, void *, unsigned), &at, 0, 0x10);
            right += good && Near(((unsigned *)(at.bits + 32 * at.pitch))[32], colors[level]);
            OK(copy, 14, (void *));
        }
        Check(good && right == 10, names[turn]);
    }
    Say(L"LEVELS END\n");
    ExitProcess(0);
}
