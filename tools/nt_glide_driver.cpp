// SPDX-License-Identifier: GPL-2.0-or-later
// GLIDE2X.DLL of NeoXP, the driver of a 3dfx card for programs: it draws
// nothing. Calls that need no answer wait in a list, and the next one that does
// takes them along to \\.\NeoGlide (src/nt/nt_glide.cpp). Glide 2 is for one
// thread, and so is the list.
extern "C"
{
#include "nt_gui.h"
}
#include "../src/nt/nt_glide.h"
#include "nt_glide_exports.inc"    // a function for each export, by tools/nt_build.py
using namespace NeoGlide;
extern "C" int _fltused = 1;
static HANDLE device = HANDLE(-1);
static Command commands[Capacity];
static unsigned data[DataWords], count, used;
static bool screen;    // has the mode of the card

static unsigned Send(unsigned ordinal, const unsigned *arguments)
{
    const CallBlock block = {unsigned(commands), count, ordinal, unsigned(arguments)};
    unsigned answer = 0, returned;
    count = used = 0;
    DeviceIoControl(device, Code, &block, sizeof block, &answer, sizeof answer, &returned, nullptr);
    return answer;
}
static unsigned Keep(const void *from, unsigned words)
{
    unsigned *to = data + used;
    for (unsigned i = 0; i < words; ++i)
        to[i] = static_cast<const unsigned *>(from)[i];
    used += words;
    return unsigned(to);
}
static void Leave()
{
    if (screen)
        ChangeDisplaySettingsW(nullptr, 0);
    screen = false;
}
// The card has the whole screen, in a mode of sixteen bits.
static unsigned Open(const unsigned *a)
{
    for (const auto &resolution : Resolutions)
        if (resolution.number == a[1] && !screen)
        {
            unsigned short mode[110] = {};    // DEVMODEW: its size, which fields, bits, width, height
            mode[34] = sizeof mode;
            const unsigned fields = 0x1c0000, values[3] = {16, resolution.width, resolution.height};
            memcpy(mode + 36, &fields, sizeof fields);
            memcpy(mode + 84, values, sizeof values);
            if (ChangeDisplaySettingsW(mode, 4))    // CDS_FULLSCREEN: it ends with the program
                return 0;
            screen = true;
            const unsigned opened = Send(Win98Glide::grSstWinOpen, a);
            if (!opened)
                Leave();
            return opened;
        }
    return 0;
}
// Every function of Glide comes here with its number and its arguments.
extern "C" unsigned STD Enter(unsigned ordinal, const unsigned *a)
{
    const Wait wait = Waits(ordinal);
    const bool polygon = wait == Wait::Polygon || wait == Wait::Indexed;
    if (polygon && a[0] < 3)
        return 0;
    if (wait == Wait::No || (polygon && a[0] > MostVertices))
    {
        if (ordinal == Win98Glide::grSstWinOpen)
            return Open(a);
        const unsigned answer = Send(ordinal, a);
        if (ordinal == Win98Glide::grSstWinClose || ordinal == Win98Glide::grGlideShutdown)
            Leave();
        return answer;
    }
    if (count == Capacity || used + MostVertices * VertexWords > DataWords)
        Send(0, nullptr);
    Command &command = commands[count++];
    command.ordinal = ordinal;
    const unsigned words = ArgumentWords(ordinal);
    for (unsigned i = 0; i < words; ++i)
        command.args[i] = wait == Wait::Vertices && a[i] ? Keep(reinterpret_cast<const void *>(a[i]), VertexWords) : a[i];
    if (wait == Wait::Texture)
        command.args[3] = Keep(reinterpret_cast<const void *>(a[3]), TextureWords);
    if (wait == Wait::Polygon)
        command.args[1] = Keep(reinterpret_cast<const void *>(a[1]), a[0] * VertexWords);
    if (wait == Wait::Indexed)
    {
        command.ordinal = Win98Glide::grDrawPolygonVertexList;
        command.args[1] = unsigned(data + used);
        for (unsigned i = 0; i < a[0]; ++i)
            Keep(reinterpret_cast<const unsigned *>(a[2]) + reinterpret_cast<const unsigned *>(a[1])[i] * VertexWords, VertexWords);
    }
    return 0;
}
// The one that answers on the stack of the coprocessor: 2^(3 + i/4) / (8 - i%4).
extern "C" double STD FogTableIndexToW(int i)
{
    double power = 8;
    for (int n = i >> 2; n > 0; --n)
        power *= 2;
    return power / (8 - (i & 3));
}
extern "C" int STD Main(HANDLE, unsigned reason, void *)
{
    if (reason == 1)
    {
        // Without a GPU there is no card, and so no driver either.
        device = CreateFileW(L"\\\\.\\NeoGlide", 0xc0000000u, 3, nullptr, 3, 0, nullptr);
        return device != HANDLE(-1);
    }
    return 1;
}
