// SPDX-License-Identifier: GPL-2.0-or-later
// What NEOGL32.DLL (tools/nt_opengl_driver.cpp) asks of \Device\NeoOpenGL
// (nt_opengl.cpp). Both are built with this file; addresses are the program's.
#pragma once
#include "../opengl_batch.h"
namespace NeoOpenGL
{
constexpr unsigned Formats = 4, DriverVersion = 0x00010000, StringBytes = 512, Strings = 4;
constexpr unsigned Capacity = 2048;    // commands that wait in a thread
constexpr unsigned ExtensionSlots = 1024;
enum Request : unsigned
{
    Describe = 1,    // {format, bits of the screen}; a PIXELFORMATDESCRIPTOR
    Texts,           // {address}: where the strings of glGetString go, each in its StringBytes
    Create,          // {format, window}; the number of the context
    Delete,          // {context}
    Share,           // {context with the lists, context that gets them}
    Current,         // {context, window, width, height}
    Call,            // CallBlock; {answer, whether the front buffer has to be shown}
    Show,            // ShowBlock; {width, height} of what was shown, 0 when nothing was
};
constexpr unsigned Code(unsigned request) { return 0x80000000u | (0x800 + request) << 2; }
struct CallBlock { unsigned context, commands, count, slot, arguments; };
struct ShowBlock
{
    unsigned context, swap;            // swap: the back buffer comes to the front first
    unsigned width, height;            // of the window now, for the next picture
    unsigned points, across, down;     // where the picture goes; address 0 is the screen itself
};
constexpr unsigned PixelFormatBytes = 40;
// A PIXELFORMATDESCRIPTOR: with and without a second buffer, two depths each.
constexpr bool DoubleBuffer(unsigned format) { return format <= 2; }
constexpr int DepthBits(unsigned format) { return format & 1 ? 24 : 16; }
constexpr int StencilBits(unsigned format) { return format & 1 ? 8 : 0; }
struct PixelFormat
{
    unsigned short size = PixelFormatBytes, version = 1;
    unsigned flags = 0x4 | 0x20;    // PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL
    unsigned char kind = 0, bits = 32, red = 8, red_at = 16, green = 8, green_at = 8, blue = 8, blue_at = 0;
    unsigned char more[7] = {}, depth, stencil, rest[3] = {};
    unsigned masks[3] = {};
    constexpr PixelFormat(unsigned format, unsigned screen) : depth((unsigned char)DepthBits(format)), stencil((unsigned char)StencilBits(format))
    {
        if (DoubleBuffer(format))
            flags |= 0x1 | 0x400;    // PFD_DOUBLEBUFFER | PFD_SWAP_COPY
        if (screen == 16)
            bits = 16, red = 5, red_at = 11, green = 6, green_at = 5, blue = 5;
    }
};
static_assert(sizeof(PixelFormat) == PixelFormatBytes);
} // namespace NeoOpenGL
